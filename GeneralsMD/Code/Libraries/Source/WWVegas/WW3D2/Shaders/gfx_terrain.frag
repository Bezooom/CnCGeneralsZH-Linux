#version 450
// Native Vulkan backend: terrain drawn from physically based materials (gfx_vk_terrain.inl, docs/TERRAIN_MATERIALS.md).
//
// Per pixel: the map cell under the pixel names up to three terrain classes (base, blend, extra blend) and at which of its four corners
// the blend layers are fully there (what the original renderer interpolated as vertex alpha). The classes are sampled from two texture
// arrays with world space coordinates, mixed by height (the higher surface wins, so sand lies between stones), lit like the remake
// assets (gfx_fixed.frag, pbrMain) and written the same way: display referred and divided by last frame's shadow and occlusion factors,
// which the lighting pass multiplies back in.

layout(location = 0) in vec3 vWorld;
layout(location = 0) out vec4 outColor;

layout(std140, set = 0, binding = 0) uniform Terrain
{
	mat4 wvp;
	mat4 world;
	mat4 prevVP;           // world space to the clip space of the previous frame
	vec4 viewport;
	vec4 camPos;           // xyz: camera in world space
	vec4 sunDir;           // xyz: direction towards the sun, w: debug view
	vec4 sunCol;           // rgb: sun light (linear), a: exposure
	vec4 sky;              // rgb: sky light (linear)
	vec4 ground;           // rgb: light bounced off the ground (linear)
	vec4 prevRect;         // viewport of the 3D scene inside last frame's screen images: x, y, width, height as fractions
	vec4 comp;             // x: 1 = last frame's sun visibility is bound, y: 1 = last frame's ambient occlusion is bound, z: shadow strength
	vec4 mapOrigin;        // xy: world position of the corner of cell (0,0), z: cells per world unit, w: weight of the height in the layer blend
	vec4 mapSize;          // xy: cells of the map, zw: 1 / (vertices of the map)
	vec4 tune0;            // x: wobble of the material borders (cells), y: depth of the height blend, z: relief (parallax) scale, w: macro variation
	vec4 tune1;            // x: stochastic tiling (0 off, 1 on), y: triplanar on, z: base colour gain, w: normal strength
	vec4 tune2;            // x: specular scale, y: occlusion strength, z: relief steps, w: texture sharpening (scale of the sampling footprint)
	vec4 tint;             // rgb: multiplies the base colour (the map's own terrain light against the light of the physically based path), a: micro shadow strength
	vec4 tune3;            // x: world units per height map step, y: wetness at the water (0 off), z: wear along roads (0 off), w: light the sunlit ground throws on slopes
	vec4 look;             // Look D2: x snow de-lilac, y ground micro-detail calm
} T;

// a: x = 1 / repeat distance (world units), y = layer of the base colour + height array, z = layer of the normal/roughness/occlusion array, w = flags
// b: x, y = the same two layers of the second variation (-1 = none), z = relief amplitude in world units, w = unused
// flags: 1 may be laid stochastically, 2 regular pattern (kept axis aligned and unshifted), 4 cliff
// c: x = layer of the meso map in the normal/roughness/occlusion array (-1 = none), y = 1 / its repeat distance, z = strength of its relief,
//    w = strength of its light / dark pattern
// d: x = 0 the meso map lies everywhere .. 1 only in patches, y = large scale variation of brightness, z = of hue (both relative to the
//    default), w = kind of ground: 0 other, 1 sand, 2 grass, 3 snow, 4 rock, 5 dirt and gravel, 6 man made
struct Layer { vec4 a; vec4 b; vec4 c; vec4 d; };
layout(std140, set = 0, binding = 1) uniform Layers { Layer layer[64]; } L;

layout(set = 0, binding = 2) uniform usampler2D cellTex;      // per cell: r, g, b = layer of base, blend, extra blend; a = corner masks (low 4 bits blend, high 4 bits extra blend)
layout(set = 0, binding = 3) uniform sampler2D auxTex;        // per height map vertex: rg = surface normal x, y; b = how much the material borders may wobble here; a = open sky over the height field
layout(set = 0, binding = 4) uniform sampler2DArray albedoArr; // rgb base colour (sRGB image), a height
layout(set = 0, binding = 5) uniform sampler2DArray nraArr;    // r, g tangent space normal x, y (OpenGL, +Y up), b roughness, a ambient occlusion
layout(set = 0, binding = 6) uniform sampler2D noiseTex;       // tiling noise: r, g smooth, b finer, a fine
layout(set = 0, binding = 7) uniform sampler2D prevVis;        // last frame's sun visibility (screen)
layout(set = 0, binding = 8) uniform sampler2D prevAo;         // last frame's ambient occlusion (screen)
layout(set = 0, binding = 9) uniform sampler2D aux2Tex;        // per height map vertex: r = level of the water over or next to it (height map steps / 255, 0 = none), g = wear of a road nearby, b = 1 inside a water area

const float PI = 3.14159265;

struct Mat { vec3 albedo; float height; vec3 n; float rough; float ao; };

// Weight of the second of two surfaces: t = 0 only the first, 1 only the second; in between the one that stands higher shows.
float heightMix(float h1, float h2, float t, float depth)
{
	float a1 = h1 * 0.8 + 1.0 - t, a2 = h2 * 0.8 + t;
	float m = max(a1, a2) - depth;
	float b1 = max(a1 - m, 0.0), b2 = max(a2 - m, 0.0);
	return b2 / (b1 + b2);
}

// Stochastic tiling: a layer that may be laid stochastically is sampled twice with different offsets (and the other variation where
// there is one), and the two are mixed by height along the contour lines of a smooth noise. The tile repeat is broken up, features
// stay whole, nothing is rotated. Returns false for layers that are laid plainly.
bool stochasticTaps(Layer l, vec2 uv, out vec3 uvA, out vec3 uvB, out float nA, out float nB, out float t)
{
	uint flags = uint(l.a.w + 0.5);
	uvA = vec3(uv, l.a.y); uvB = uvA; nA = l.a.z; nB = l.a.z; t = 0.0;
	if (T.tune1.x < 0.5 || (flags & 1u) == 0u)
		return false;
	float k = textureLod(noiseTex, uv * 0.085 + 0.37, 0.0).r;
	float idx = k * 10.0;
	float i0 = floor(idx), f = idx - i0;
	bool hasB = l.b.x >= 0.0;
	bool odd = fract(i0 * 0.5) > 0.25;
	uvA = vec3(uv + sin(vec2(3.0, 7.0) * i0), (hasB && odd) ? l.b.x : l.a.y);
	uvB = vec3(uv + sin(vec2(3.0, 7.0) * (i0 + 1.0)), (hasB && !odd) ? l.b.x : l.a.y);
	nA = (hasB && odd) ? l.b.y : l.a.z;
	nB = (hasB && !odd) ? l.b.y : l.a.z;
	t = smoothstep(0.34, 0.66, f);
	return true;
}

// One planar projection of a layer. wp: the two world coordinates of the projection plane (image up = second coordinate up).
void samplePlanar(Layer l, vec2 wp, vec2 dwx, vec2 dwy, float fpScale, out vec4 ah, out vec4 nra)
{
	float s = l.a.x;
	float fp = s * fpScale;
	vec2 uv = vec2(wp.x, -wp.y) * s, dx = vec2(dwx.x, -dwx.y) * fp, dy = vec2(dwy.x, -dwy.y) * fp;
	vec3 uvA, uvB; float nA, nB, t;
	if (stochasticTaps(l, uv, uvA, uvB, nA, nB, t))
	{
		vec4 ahA = textureGrad(albedoArr, uvA, dx, dy);
		vec4 ahB = textureGrad(albedoArr, uvB, dx, dy);
		float w = heightMix(ahA.a, ahB.a, t, 0.10);
		ah = mix(ahA, ahB, w);
		vec4 a = vec4(0.5, 0.5, 1.0, 1.0), b = vec4(0.5, 0.5, 1.0, 1.0);
		if (w < 0.999) a = textureGrad(nraArr, vec3(uvA.xy, nA), dx, dy);
		if (w > 0.001) b = textureGrad(nraArr, vec3(uvB.xy, nB), dx, dy);
		nra = mix(a, b, w);
	}
	else
	{
		ah = textureGrad(albedoArr, uvA, dx, dy);
		nra = textureGrad(nraArr, vec3(uvA.xy, nA), dx, dy);
	}
}

// Height (0 lowest .. 1 highest) of a layer's surface as samplePlanar lays it, for the relief search
float layerHeight(Layer l, vec2 wp, float lod)
{
	vec2 uv = vec2(wp.x, -wp.y) * l.a.x;
	vec3 uvA, uvB; float nA, nB, t;
	if (stochasticTaps(l, uv, uvA, uvB, nA, nB, t))
	{
		float hA = textureLod(albedoArr, uvA, lod).a, hB = textureLod(albedoArr, uvB, lod).a;
		return mix(hA, hB, heightMix(hA, hB, t, 0.10));
	}
	return textureLod(albedoArr, uvA, lod).a;
}

vec3 tangentNormal(vec4 nra, float nrmScale)
{
	vec2 xy = (nra.rg * 2.0 - 1.0) * nrmScale;
	return vec3(xy, sqrt(max(1.0 - min(dot(xy, xy), 1.0), 0.0)));
}

// A layer at world position p on a surface with normal ng. tw: weights of the projections along x, y and z (0, 0, 1 on gentle ground;
// on steep faces the side projections take over so the material is not stretched down the slope).
Mat sampleLayer(uint id, vec3 p, vec3 dpx, vec3 dpy, vec3 ng, vec3 tw, float fpScale, float nrmScale)
{
	Layer l = L.layer[min(id, 63u)];
	vec4 ah = vec4(0.0), nra = vec4(0.0);
	vec3 n = vec3(0.0);
	if (tw.z > 0.004)
	{
		vec4 a, r;
		samplePlanar(l, p.xy, dpx.xy, dpy.xy, fpScale, a, r);
		vec3 t = tangentNormal(r, nrmScale);
		n += tw.z * normalize(vec3(t.xy + ng.xy, t.z * ng.z));
		ah += tw.z * a; nra += tw.z * r;
	}
	if (tw.x > 0.004)
	{
		vec4 a, r;
		samplePlanar(l, p.yz, dpx.yz, dpy.yz, fpScale, a, r);
		vec3 t = tangentNormal(r, nrmScale);
		t = vec3(t.xy + ng.yz, t.z * abs(ng.x));
		n += tw.x * normalize(vec3(t.z * sign(ng.x), t.x, t.y));
		ah += tw.x * a; nra += tw.x * r;
	}
	if (tw.y > 0.004)
	{
		vec4 a, r;
		samplePlanar(l, p.xz, dpx.xz, dpy.xz, fpScale, a, r);
		vec3 t = tangentNormal(r, nrmScale);
		t = vec3(t.xy + ng.xz, t.z * abs(ng.y));
		n += tw.y * normalize(vec3(t.x, t.z * sign(ng.y), t.y));
		ah += tw.y * a; nra += tw.y * r;
	}
	Mat m;
	m.albedo = ah.rgb; m.height = ah.a; m.n = n; m.rough = nra.b; m.ao = nra.a;
	return m;
}

vec3 encode(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

// The same environment as the remake assets see (gfx_fixed.frag)
vec3 environment(vec3 d, float rough, vec3 sun)
{
	vec3 sky = T.sky.rgb;
	vec3 zenith = sky * vec3(0.72, 0.90, 1.22);
	vec3 horizon = sky * 1.55 + T.sunCol.rgb * 0.10;
	vec3 col = mix(horizon, zenith, pow(max(d.z, 0.0), mix(0.45, 1.0, rough)));
	col += T.sunCol.rgb * (0.30 * pow(max(dot(d, sun), 0.0), mix(40.0, 4.0, rough)));
	float blur = mix(0.04, 0.75, rough);
	return mix(T.ground.rgb, col, smoothstep(-blur, blur, d.z));
}

vec3 envBrdf(vec3 f0, float rough, float nov)
{
	vec4 r = rough * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
	float a004 = min(r.x * r.x, exp2(-9.28 * nov)) * r.x + r.y;
	vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
	return f0 * ab.x + ab.y;
}

// Blend weights of the (up to three) layers of the cell under map position g (in cells)
void cellLayers(vec2 g, out uvec3 ids, out vec3 w)
{
	g = clamp(g, vec2(0.0), T.mapSize.xy - 0.001);
	ivec2 c = ivec2(floor(g));
	vec2 f = g - vec2(c);
	uvec4 cell = texelFetch(cellTex, c, 0);
	vec4 cw = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), f.x * f.y, (1.0 - f.x) * f.y);		// corners (x,y) (x+1,y) (x+1,y+1) (x,y+1)
	uint mb = cell.a & 15u, mc = cell.a >> 4;
	float aB = dot(cw, vec4(float(mb & 1u), float((mb >> 1) & 1u), float((mb >> 2) & 1u), float((mb >> 3) & 1u)));
	float aC = dot(cw, vec4(float(mc & 1u), float((mc >> 1) & 1u), float((mc >> 2) & 1u), float((mc >> 3) & 1u)));
	ids = cell.rgb;
	w = vec3((1.0 - aB) * (1.0 - aC), aB * (1.0 - aC), aC);
	if (ids.y == ids.x) { w.x += w.y; w.y = 0.0; }
	if (ids.z == ids.x) { w.x += w.z; w.z = 0.0; }
	else if (ids.z == ids.y) { w.y += w.z; w.z = 0.0; }
}

void main()
{
	vec3 p = vWorld;
	vec3 dpx = dFdx(p), dpy = dFdy(p);
	int debug = int(T.sunDir.w + 0.5);
	vec3 v = normalize(T.camPos.xyz - p);

	// the height field: smooth surface normal, and how far the borders between materials may wander here
	vec2 g = (p.xy - T.mapOrigin.xy) * T.mapOrigin.z;
	vec4 aux = textureLod(auxTex, (g + 0.5) * T.mapSize.zw, 0.0);
	vec3 ng;
	ng.xy = (aux.rg * 255.0 - 128.0) / 127.0;
	ng.z = sqrt(max(1.0 - dot(ng.xy, ng.xy), 0.0004));
	ng = normalize(ng);

	// The map says which materials meet in a cell and along which of its edges and diagonals. Looked up at a position that is pushed
	// around by a smooth noise, the straight and 45 degree borders of the cell grid become irregular ones.
	vec2 wob = textureLod(noiseTex, p.xy * (1.0 / 310.0), 0.0).rg - 0.5 + 0.5 * (textureLod(noiseTex, p.xy * (1.0 / 97.0) + 0.31, 0.0).gr - 0.5);
	uvec3 ids; vec3 w;
	cellLayers(g + wob * (2.0 * T.tune0.x * aux.b), ids, w);

	// steep faces: project from the sides as well
	vec3 tw = vec3(0.0, 0.0, 1.0);
	if (T.tune1.y > 0.5)
	{
		float steep = smoothstep(0.86, 0.62, ng.z);
		if (steep > 0.0)
		{
			vec3 b = pow(abs(ng), vec3(4.0));
			b /= (b.x + b.y + b.z);
			tw = mix(tw, b, steep);
		}
	}

	// Relief: the surface of the material is searched along the view ray below the terrain's own surface (parallax occlusion). The highest
	// points of a material lie on the terrain surface and everything else below it, so what stands on the ground keeps its contact.
	// Done for the layer that dominates the pixel, on gentle ground, and only as far as the height map is resolved on screen.
	vec3 ps = p;
	if (T.tune0.z > 0.0 && tw.z > 0.6)
	{
		uint dom = w.x >= max(w.y, w.z) ? ids.x : (w.y >= w.z ? ids.y : ids.z);
		Layer dl = L.layer[min(dom, 63u)];
		vec2 tsz = vec2(textureSize(albedoArr, 0).xy) * dl.a.x;
		float lod = max(0.5 * log2(max(dot(dpx.xy * tsz, dpx.xy * tsz), dot(dpy.xy * tsz, dpy.xy * tsz))), 0.0);
		float amount = dl.b.z * T.tune0.z * clamp(4.0 - lod, 0.0, 1.0) * smoothstep(0.6, 0.85, tw.z);
		if (amount > 0.02)
		{
			vec2 shift = v.xy / max(v.z, 0.30) * amount;		// horizontal travel of the view ray across the full depth of the relief
			float steps = clamp(T.tune2.z, 2.0, 32.0), dstep = 1.0 / steps;
			float d = 0.0, prevD = 0.0;
			float surf = 1.0 - layerHeight(dl, p.xy, lod), prevSurf = surf;		// depth of the surface below the top, 0..1
			for (int i = 0; i < 32 && d < surf; ++i)
			{
				prevD = d; prevSurf = surf;
				d += dstep;
				surf = 1.0 - layerHeight(dl, p.xy - shift * d, lod);
			}
			float over = d - surf, under = prevSurf - prevD;
			float hit = (over + under) > 1e-5 ? mix(d, prevD, clamp(over / (over + under), 0.0, 1.0)) : d;
			ps.xy = p.xy - shift * hit;
			// the cell lookup follows, so that the borders between materials sit on the displaced surface too
			vec2 g2 = (ps.xy - T.mapOrigin.xy) * T.mapOrigin.z;
			cellLayers(g2 + wob * (2.0 * T.tune0.x * aux.b), ids, w);
		}
	}

	// Look D2 quiet ground (T.look.y): at the gameplay camera, remove negative mip sharpening bias and calm fine detail normals
	// and micro-shadowing so sand stays smooth and lets units read first; large-scale variation (dunes, roads, macro patches) stays.
	float calmAmt = clamp(T.look.y, 0.0, 1.5);
	float calmFar = smoothstep(120.0, 340.0, length(T.camPos.xyz - p)) * calmAmt;
	float fpScale = mix(T.tune2.w, mix(0.95, 1.25, clamp(calmFar, 0.0, 1.0)), min(calmAmt, 1.0));
	float nrmScale = T.tune1.w * mix(1.0, mix(0.90, 0.55, clamp(calmFar, 0.0, 1.0)), min(calmAmt, 1.0));
	Mat m[3];
	float a[3];
	float amax = -1e9;
	float fine = textureLod(noiseTex, ps.xy * (1.0 / 23.0), 0.0).a;		// breaks the border between two surfaces that are both smooth
	for (int i = 0; i < 3; ++i)
	{
		a[i] = -1e9;
		if (w[i] > 0.004)
		{
			m[i] = sampleLayer(ids[i], ps, dpx, dpy, ng, tw, fpScale, nrmScale);
			a[i] = (mix(m[i].height, fine, 0.25) - 0.5) * T.mapOrigin.w + w[i];
			amax = max(amax, a[i]);
		}
	}
	float depth = max(T.tune0.y, 0.01);
	vec3 albedo = vec3(0.0), n = vec3(0.0), bw = vec3(0.0);
	float rough = 0.0, aoMap = 0.0, height = 0.0, tot = 0.0;
	for (int i = 0; i < 3; ++i)
	{
		if (w[i] > 0.004)
		{
			float b = max(a[i] - amax + depth, 0.0) * clamp(w[i] * 12.0, 0.0, 1.0);
			bw[i] = b;
			albedo += m[i].albedo * b; n += m[i].n * b; rough += m[i].rough * b; aoMap += m[i].ao * b; height += m[i].height * b; tot += b;
		}
	}
	tot = max(tot, 1e-5);
	albedo /= tot; rough /= tot; aoMap /= tot; height /= tot; bw /= tot;
	n = normalize(n + ng * 1e-4);

	// What the ground shows from the game camera. A scan that is right at 30 cm per unit is fine noise from 300 units up, so every material
	// has a meso map laid over it in world space (wind ripples and drifts on sand, tufts and clumps in grass, drifts on snow, lumps and
	// stains on dirt, beds and cracks on cliff faces: tools/terrain_meso.py): its relief bends the normal, its value lightens and darkens
	// the base colour, its mask shifts the hue (dry grass, the hollows of snow, rusty beds of rock).
	vec4 mac1 = textureLod(noiseTex, p.xy * (1.0 / 1730.0) + 0.13, 0.0);
	vec4 mac2 = textureLod(noiseTex, p.xy * (1.0 / 523.0) + 0.71, 0.0);
	vec4 mac3 = textureLod(noiseTex, p.xy * (1.0 / 167.0) + 0.29, 0.0);
	vec3 mesoN = vec3(0.0);
	float mesoV = 0.0, mesoM = 0.0, macV = 0.0, macH = 0.0;
	vec3 hueAxis = vec3(0.0);			// the colour a kind of ground moves towards where it is drier, older or dirtier
	for (int i = 0; i < 3; ++i)
	{
		if (bw[i] > 0.004)
		{
			Layer l = L.layer[min(ids[i], 63u)];
			macV += bw[i] * l.d.y; macH += bw[i] * l.d.z;
			int kind = int(l.d.w + 0.5);
			hueAxis += bw[i] * (kind == 1 ? vec3(0.07, 0.0, -0.10) : kind == 2 ? vec3(0.20, 0.05, -0.22) : kind == 3 ? vec3(-0.06, -0.02, 0.05)
				: kind == 4 ? vec3(0.10, 0.0, -0.13) : kind == 5 ? vec3(0.07, 0.0, -0.08) : vec3(0.02, 0.0, -0.03));
			if (l.c.x >= 0.0)
			{
				float s = l.c.y;
				float where = bw[i] * mix(1.0, smoothstep(0.42, 0.60, mac2.b * 0.6 + mac3.r * 0.4), l.d.x);
				bool cliff = (uint(l.a.w + 0.5) & 4u) != 0u;
				vec4 t = vec4(0.5);
				if (!cliff)
				{
					t = textureGrad(nraArr, vec3(vec2(ps.x, -ps.y) * s, l.c.x), vec2(dpx.x, -dpx.y) * s, vec2(dpy.x, -dpy.y) * s);
					mesoN += where * l.c.z * vec3(t.rg * 2.0 - 1.0, 0.0);
				}
				else if (tw.x + tw.y > 0.02)
				{
					// cliff faces: the beds lie level, so the map is laid on the two side projections (image up = up)
					vec4 tx = textureGrad(nraArr, vec3(vec2(p.y, -p.z) * s, l.c.x), vec2(dpx.y, -dpx.z) * s, vec2(dpy.y, -dpy.z) * s);
					vec4 ty = textureGrad(nraArr, vec3(vec2(p.x, -p.z) * s, l.c.x), vec2(dpx.x, -dpx.z) * s, vec2(dpy.x, -dpy.z) * s);
					float side = tw.x + tw.y;
					t = mix(vec4(0.5), (tx * tw.x + ty * tw.y) / side, side);
					vec2 ax = tx.rg * 2.0 - 1.0, ay = ty.rg * 2.0 - 1.0;
					mesoN += where * l.c.z * (tw.x * vec3(0.0, ax.x, ax.y) + tw.y * vec3(ay.x, 0.0, ay.y));
				}
				mesoV += where * l.c.w * (t.b - 0.5) * 2.0;
				mesoM += where * (t.a - 0.5) * 2.0;
			}
		}
	}
	n = normalize(n + mesoN);
	// macro variation in world space: soft patches from 70 to 900 units of lighter / darker, drier / lusher, smoother / rougher ground
	float mv = (mac1.r - 0.5) * 1.2 + (mac2.g - 0.5) * 0.9 + (mac2.b - 0.5) * 0.5 + (mac3.g - 0.5) * 0.45;
	float mh = (mac1.g - 0.5) * 1.3 + (mac2.r - 0.5) * 0.8 + (mac3.b - 0.5) * 0.4;
	float macro = T.tune0.w * 12.5;		// 1 at the default of 0.08
	albedo *= max(1.0 + (mv * 0.08 * macV + mesoV) * macro, 0.2);
	float hue = mh * 1.6 + mesoM * 0.5;
	hue = hue > 0.0 ? hue : hue * 0.4;		// mostly towards the dry side: the base colour is the lush one
	albedo *= max(vec3(1.0) + hueAxis * (hue * macH * macro), vec3(0.3));
	rough = clamp(rough + (mac2.r - 0.5) * T.tune0.w * 1.2, 0.045, 1.0);

	// Roads wear the ground beside them down: grass gives way to trodden earth, sand and dirt are packed and darker, snow is dirty.
	// Water: the ground is wet in a band above the water line (darker, more saturated, smoother) and loses light with depth below it.
	vec3 resp = vec3(0.0);		// how the kinds of ground at this pixel answer to: x wear, y wetness, z snow (dirt instead of bare earth)
	for (int i = 0; i < 3; ++i)
	{
		if (bw[i] > 0.004)
		{
			int kind = int(L.layer[min(ids[i], 63u)].d.w + 0.5);
			resp += bw[i] * (kind == 1 ? vec3(0.45, 1.0, 0.0) : kind == 2 ? vec3(1.0, 0.6, 0.0) : kind == 3 ? vec3(0.8, 0.15, 1.0)
				: kind == 4 ? vec3(0.0, 0.7, 0.0) : kind == 5 ? vec3(0.4, 1.0, 0.0) : kind == 6 ? vec3(0.0, 0.75, 0.0) : vec3(0.3, 0.8, 0.0));
		}
	}
	vec4 aux2 = textureLod(aux2Tex, (g + 0.5) * T.mapSize.zw, 0.0);
	if (T.tune3.z > 0.0 && aux2.g > 0.02 && resp.x > 0.0)
	{
		float wear = smoothstep(0.30, 0.95, aux2.g + (mac3.r - 0.5) * 0.55 + (fine - 0.5) * 0.35) * resp.x * T.tune3.z;
		float lum = dot(albedo, vec3(0.3, 0.5, 0.2));
		vec3 earth = mix(lum * vec3(1.08, 0.96, 0.78) * 0.92, albedo * vec3(0.80, 0.77, 0.72), resp.z);
		albedo = mix(albedo, earth, wear * 0.75);
		rough = mix(rough, 0.80, wear * 0.4);
	}
	float level = texelFetch(aux2Tex, ivec2(clamp(g + 0.5, vec2(0.0), T.mapSize.xy)), 0).r * 255.0;
	if (T.tune3.y > 0.0 && level > 0.5)
	{
		float above = p.z - level * T.tune3.x;		// world units above the water
		float inside = smoothstep(0.05, 0.6, aux2.b) * min(T.tune3.y, 1.0);		// the water area ends somewhere up the bank, often on a cell edge
		float wet = (1.0 - smoothstep(0.2, 3.2, above + (fine - 0.5) * 1.6 + (mac3.a - 0.5) * 1.8)) * resp.y * inside;
		float lum = dot(albedo, vec3(0.3, 0.5, 0.2));
		albedo = mix(vec3(lum), albedo, 1.0 + 0.25 * wet) * mix(1.0, 0.62, wet);
		rough = mix(rough, 0.26, wet * 0.8);
		albedo *= mix(vec3(1.0), vec3(0.40, 0.60, 0.64), smoothstep(0.0, 24.0, -above) * inside);
	}
	albedo = max(albedo, vec3(0.0));
	albedo *= T.tune1.z * T.tint.rgb;
	aoMap = mix(1.0, aoMap, T.tune2.y);
	// Snow passes light on under its surface: its hollows are not dark, and its small relief shades softly. Without this a snow field
	// from the game camera is grey mottled slush.
	float snow = resp.z;
	// Look D2 snow de-lilac (cherry-picked from branch vivid; snow kind == 3 only, zero change to sand, grass, dirt or rock)
	if (T.look.x > 0.0 && snow > 0.004)
	{
		float sk = clamp(T.look.x, 0.0, 1.5) * snow;
		float vl = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
		albedo = max(mix(vec3(vl), albedo, 1.0 - 0.40 * sk), vec3(0.0));
		albedo *= mix(vec3(1.0), vec3(0.95, 1.07, 1.00) * 1.04, sk);
	}
	aoMap = mix(aoMap, 1.0, snow * 0.75);
	n = normalize(n + ng * (snow * 1.2));

	vec3 l = normalize(T.sunDir.xyz);
	float nov = max(dot(n, v), 1e-3);
	float nol = max(dot(n, l), 0.0);
	nol *= smoothstep(-0.10, 0.05, dot(ng, l));
	// crevices are shadowed from the sun as well: the lower the sun over the surface and the deeper the crevice, the more (micro shadowing from
	// the occlusion map; open ground has occlusion 1 and is not touched)
	float micro = clamp(max(dot(ng, l), 0.0) + 2.0 * aoMap * aoMap - 1.0, 0.0, 1.0);
	float msStrength = T.tint.a * mix(1.0, mix(0.85, 0.45, clamp(calmFar, 0.0, 1.0)), min(calmAmt, 1.0));
	nol *= mix(1.0, micro, msStrength);

	// roughness is raised where the normal changes faster than the pixel grid can show
	vec3 dnx = dFdx(n), dny = dFdy(n);
	float al = rough * rough;
	float a2 = clamp(al * al + min(0.5 * (dot(dnx, dnx) + dot(dny, dny)), 0.18), 1e-5, 1.0);
	float roughF = sqrt(sqrt(a2));

	// Reflectance of a dielectric, tinted three quarters of the way to the hue of the base colour: the scanned base colours already hold the
	// surface reflection of the ground, and a white 4 % on top greys strongly coloured ground (ochre sand has almost no blue of its own).
	vec3 f0 = 0.04 * mix(vec3(1.0), clamp(albedo / max(dot(albedo, vec3(0.3, 0.5, 0.2)), 1e-4), 0.0, 3.0), 0.75);
	vec3 h = normalize(l + v);
	float noh = max(dot(n, h), 0.0), voh = max(dot(v, h), 0.0);
	float dd = noh * noh * (a2 - 1.0) + 1.0;
	float D = a2 / (PI * dd * dd);
	float vis = 0.5 / max(nol * sqrt(nov * nov * (1.0 - a2) + a2) + nov * sqrt(nol * nol * (1.0 - a2) + a2), 1e-4);
	vec3 F = f0 + (1.0 - f0) * pow(1.0 - voh, 5.0);
	vec3 direct = (albedo * (1.0 - F) + min(D * vis, 60.0) * F * PI * T.tune2.x) * T.sunCol.rgb * nol;

	// last frame's screen space factors at this point (reprojected with last frame's camera)
	float sunVis = 1.0, aoScreen = 1.0, comp = 1.0;
	if (T.comp.x + T.comp.y > 0.5)
	{
		vec4 pc = T.prevVP * vec4(p, 1.0);
		vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
		if (pc.w > 0.0 && q.x > 0.0 && q.x < 1.0 && q.y > 0.0 && q.y < 1.0)
		{
			vec2 suv = q * T.prevRect.zw + T.prevRect.xy;
			float vv = T.comp.x > 0.5 ? textureLod(prevVis, suv, 0.0).r : 1.0;
			aoScreen = T.comp.y > 0.5 ? textureLod(prevAo, suv, 0.0).r : 1.0;
			float st = max(T.comp.z, 0.05);
			sunVis = clamp((vv - (1.0 - st)) / st, 0.0, 1.0);
			comp = max(max(vv, 1.0 - st) * aoScreen, 0.08);
		}
	}

	// aux.a: how much of the sky the height field leaves open at this point (pits, the foot of a cliff)
	float ao = aoMap * aoScreen * mix(1.0, aux.a * aux.a, T.tune2.y);
	vec3 skyAvg = T.sky.rgb * 1.10;
	vec3 irradiance = mix(T.ground.rgb, skyAvg, n.z * 0.5 + 0.5);
	// A slope faces the sunlit plain around it. The environment of the remake assets knows only a dim average ground; for the terrain's own
	// cliffs and banks that leaves every face the sun misses nearly black, where open ground lights them from below.
	irradiance += T.tune3.w * (1.0 - ng.z) * 0.5 * (T.sunCol.rgb * max(l.z, 0.0) + skyAvg);
	vec3 envF = envBrdf(f0, roughF, nov) * T.tune2.x;
	float specOcc = clamp(pow(nov + ao, exp2(-16.0 * roughF - 1.0)) - 1.0 + ao, 0.0, 1.0);
	vec3 r = reflect(-v, n);
	r = normalize(mix(r, n, roughF * roughF * 0.6));
	vec3 ambient = albedo * irradiance * ao * (1.0 - max(envF.r, max(envF.g, envF.b))) + environment(r, roughF, l) * envF * specOcc;

	vec3 lin = (direct * sunVis + ambient) * T.sunCol.a;
	vec3 disp = encode(lin) / comp;
	if (debug == 1) disp = encode(albedo);
	else if (debug == 2) disp = n * 0.5 + 0.5;
	else if (debug == 3) disp = vec3(rough);
	else if (debug == 4) disp = vec3(aoMap);
	else if (debug == 5) disp = vec3(height);
	else if (debug == 6) disp = bw;
	else if (debug == 7) disp = fract(vec3(ids) * vec3(0.37, 0.61, 0.83)) * w.x + fract(vec3(ids.yzx) * vec3(0.37, 0.61, 0.83)) * w.y;
	else if (debug == 8) disp = vec3(sunVis, aoScreen, comp);
	else if (debug == 9) disp = ng * 0.5 + 0.5;
	else if (debug == 10) disp = tw;
	else if (debug == 11) disp = encode(direct * sunVis) / comp;
	else if (debug == 12) disp = encode(ambient) / comp;
	else if (debug == 13) disp = vec3(aux.b);
	if (any(isnan(disp))) disp = vec3(0.0);
	outColor = vec4(min(disp, vec3(8.0)), 1.0);
}
