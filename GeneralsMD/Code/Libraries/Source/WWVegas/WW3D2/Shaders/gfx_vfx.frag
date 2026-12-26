#version 450
// Native Vulkan backend: remake effects (gfx_vk_vfx.inl, docs/REMAKE_EFFECTS.md). One fragment stage for every kind of effect draw:
//   0  flipbook with six light maps: frames of an atlas, blended along motion vectors, lit by the sun, the sky and the event lights
//      through the six maps, emissive through a colour ramp in HDR, faded where it meets the scene
//   1  sprite, alpha blended (debris, dust rings), lit or not
//   2  sprite, additive (glows, sparks)
//   3  shadow of a flipbook cloud on the ground (multiplies the scene)
//   4  decal on the ground: base colour, normal, roughness, optional emissive; lit like the terrain under it
//   5  beam column (Particle Cannon): a card around the axis; the fragment intersects its view ray with nested cylinders (core, sheath,
//      helix, halo, fringe) and reads a tiling texture that scrolls along the column, plus the glow of the air around it
//   6  scar: a ribbon decal along the path of a beam, with a birth time per vertex: the melt glows through a cooling ramp by its age
//
// The scene image is display referred (see gfx_fixed.frag, pbrEncode): light is computed linear here and encoded before it is blended.

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vFrame;
layout(location = 2) in vec4 vTint;
layout(location = 3) in vec4 vParams;
layout(location = 4) in vec3 vRight;
layout(location = 5) in vec3 vUp;
layout(location = 6) in vec3 vWorld;

layout(location = 0) out vec4 outColor;

layout(std140, set = 0, binding = 0) uniform Vfx
{
	mat4 viewProj;
	mat4 shadowVP;
	mat4 prevVP;
	vec4 viewport;
	vec4 camPos;
	vec4 depthParams;
	vec4 mat0;
	vec4 mat1;
	vec4 sunDir;
	vec4 sunCol;
	vec4 skyCol;
	vec4 gndCol;
	vec4 prevRect;
	vec4 comp;
	vec4 camFwd;
	vec4 lightCfg;
	vec4 lightPos[8];
	vec4 lightCol[8];
} U;

layout(set = 0, binding = 1) uniform sampler2D t0;       // flipbook: light maps right, top, back + alpha   | sprite: colour   | decal: base colour, coverage in alpha
layout(set = 0, binding = 2) uniform sampler2D t1;       // flipbook: light maps left, bottom, front + emissive scalar        | decal: normal
layout(set = 0, binding = 3) uniform sampler2D t2;       // flipbook: unlit colour (premultiplied)                            | decal: roughness
layout(set = 0, binding = 4) uniform sampler2D t3;       // flipbook: motion vectors                                          | decal: emissive
layout(set = 0, binding = 5) uniform sampler2D t4;       // flipbook: emissive colour ramp (256 x 1, HDR)
layout(set = 0, binding = 6) uniform sampler2D sceneDepth;
layout(set = 0, binding = 7) uniform sampler2D shadowMap;
layout(set = 0, binding = 8) uniform sampler2D prevVis;   // decals: last frame's sun visibility | distortion: the scene drawn so far
layout(set = 0, binding = 9) uniform sampler2D prevAo;
layout(set = 0, binding = 10) uniform sampler2D t5;      // flipbook: emissive index (BC4), when mat1.y = 1; else the alpha of t1

const float PI = 3.14159265;
const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

vec3 encode(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

float noiseAngle() { return 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))); }

// The sun's shadow at a point of a particle: a few wide taps, a cloud takes the shadow of what stands beside it softly.
float sunShadow(vec3 p, float spread)
{
	float size = U.sunDir.w;
	if (size < 1.0) return 1.0;
	vec4 lc = U.shadowVP * vec4(p, 1.0);
	vec2 suv = vec2(lc.x * 0.5 + 0.5, 0.5 - lc.y * 0.5);
	if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0 || lc.z > 1.0) return 1.0;
	float texelWorld = U.skyCol.a / size;
	float zr = lc.z - (texelWorld * 2.0 + 0.3) / U.sunCol.a;
	float ang = noiseAngle();
	mat2 rot = mat2(cos(ang), sin(ang), -sin(ang), cos(ang));
	const vec2 disk[5] = vec2[](vec2(0.0, 0.0), vec2(0.7, 0.2), vec2(-0.3, 0.75), vec2(-0.75, -0.25), vec2(0.25, -0.8));
	float lit = 0.0;
	for (int i = 0; i < 5; ++i)
		lit += texture(shadowMap, suv + rot * disk[i] * (spread / U.skyCol.a)).r < zr ? 0.0 : 1.0;
	return lit / 5.0;
}

// distance along the view direction of the scene behind this fragment, minus the fragment's own
float depthBehind()
{
	float d = texture(sceneDepth, gl_FragCoord.xy / U.depthParams.zw).r;
	if (d >= 0.99999) return 1e6;
	float sceneZ = U.depthParams.y / (d + U.depthParams.x);
	float fragZ = U.depthParams.y / (gl_FragCoord.z + U.depthParams.x);
	return sceneZ - fragZ;
}

float softFade(float distance)
{
	if (distance <= 0.0) return 1.0;
	float f = clamp(depthBehind() / distance, 0.0, 1.0);
	return f * f * (3.0 - 2.0 * f);
}

// texture coordinates of a cell of the atlas
vec2 cellUv(float frame, vec2 uv)
{
	vec2 grid = U.mat0.yz;
	float f = floor(frame + 0.5);
	vec2 cell = vec2(mod(f, grid.x), floor(f / grid.x));
	return (cell + clamp(uv, vec2(0.004), vec2(0.996))) / grid;
}

// An event light on an effect particle at relative distance rr (distance / the light's radius). lightCol.w > 0 is a soft limit in units of
// the sun's irradiance: near a very strong source (the Particle Cannon's strike) every cloud would otherwise be lit far past white over a
// wide area and read as one pale veil; with the limit the clouds near it stay a few times brighter than sunlit ones and keep their shading.
vec3 lightOnParticle(int k, float rr)
{
	vec3 col = U.lightCol[k].rgb / (1.0 + rr * rr);
	float cap = U.lightCol[k].w * PI * max(max(U.sunCol.r, U.sunCol.g), max(U.sunCol.b, 0.05));
	if (cap > 0.0) col *= cap / (cap + max(col.r, max(col.g, col.b)));
	return col;
}

// Light added over what is already there, in the display referred image: the step from "what is under it" to "that plus the light".
// Plain addition of encoded values makes faint glows far too strong (the encoding is steep near black).
vec3 addEncoded(vec3 under, vec3 light) { return encode(under + light) - encode(under); }

void flipbook()
{
	vec2 grid = U.mat0.yz;
	float f = clamp(vFrame.z, 0.0, 1.0);
	bool mirror = vFrame.w > 0.5;
	vec2 uv = vUv;
	if (mirror) uv.x = 1.0 - uv.x;
	vec2 dx = dFdx(vUv) / grid, dy = dFdy(vUv) / grid;
	// frame blending along the motion vectors of the first frame: it is moved forward by the blend factor, the next one back by the rest
	vec2 mv = (textureGrad(t3, cellUv(vFrame.x, uv), dx, dy).rg - 0.5) * 2.0 * U.mat0.w;
	vec2 uvA = cellUv(vFrame.x, uv - mv * f), uvB = cellUv(vFrame.y, uv + mv * (1.0 - f));
	vec4 A = mix(textureGrad(t0, uvA, dx, dy), textureGrad(t0, uvB, dx, dy), f);
	vec4 B = mix(textureGrad(t1, uvA, dx, dy), textureGrad(t1, uvB, dx, dy), f);
	vec4 C = mix(textureGrad(t2, uvA, dx, dy), textureGrad(t2, uvB, dx, dy), f);
	if (mirror) { float r = A.r; A.r = B.r; B.r = r; }

	// A cloud that reaches the border of its cell would show the quad as a rectangle: everything fades out over the outer part of the cell
	// (sets are asked to keep that part empty; not all do).
	vec2 inner = smoothstep(vec2(0.0), vec2(0.09), vUv) * smoothstep(vec2(0.0), vec2(0.09), vec2(1.0) - vUv);
	float border = inner.x * inner.y;
	A *= border; B.rgb *= border;
	float alpha = A.a * vTint.a;
	// The emissive index: its own single channel texture when the set has one. In the alpha of a BC7 block it lost its fine steps (4 x 4
	// texel plateaus), and the ramp turns one step into a visible jump of brightness: the nuclear fireball showed square blocks.
	float emisIndex = B.a;
	if (U.mat1.y > 0.5)
		emisIndex = mix(textureGrad(t5, uvA, dx, dy).r, textureGrad(t5, uvB, dx, dy).r, f) * border;
	vec3 emisRamp = textureLod(t4, vec2((clamp(emisIndex, 0.0, 1.0) * 255.0 + 0.5) / 256.0, 0.5), 0.0).rgb;
	vec3 emissive = emisRamp * vParams.x * U.gndCol.a * border;
	if (alpha < 0.002 && max(emissive.r, max(emissive.g, emissive.b)) < 0.002) discard;

	// the six maps: light arriving from +right, +up, from behind, from -right, -up, from the viewer's side
	vec3 LA = A.rgb * A.rgb * U.mat1.x, LB = B.rgb * B.rgb * U.mat1.x;
	vec3 R = normalize(vRight), Uy = normalize(vUp), N = normalize(cross(vRight, vUp));		// N points at the viewer
	mat3 wA = mat3(0.0), wB = mat3(0.0);		// columns: rgb weight of each map

	// sky above, ground below, spread over the lobes by where each of them looks
	vec3 axA[3] = vec3[](R, Uy, -N), axB[3] = vec3[](-R, -Uy, N);
	for (int i = 0; i < 3; ++i)
	{
		wA[i] = U.mat1.w * 0.5 * PI * mix(U.gndCol.rgb, U.skyCol.rgb, axA[i].z * 0.5 + 0.5);
		wB[i] = U.mat1.w * 0.5 * PI * mix(U.gndCol.rgb, U.skyCol.rgb, axB[i].z * 0.5 + 0.5);
	}
	// the sun, shadowed by the scene
	{
		vec3 d = normalize(U.sunDir.xyz);
		vec3 c = vec3(dot(d, R), dot(d, Uy), -dot(d, N));
		vec3 pos = max(c, vec3(0.0)), neg = max(-c, vec3(0.0));
		vec3 sun = U.sunCol.rgb * PI * sunShadow(vWorld, 9.0);
		for (int i = 0; i < 3; ++i) { wA[i] += sun * pos[i] * pos[i]; wB[i] += sun * neg[i] * neg[i]; }
	}
	// event lights (explosions, beams): per pixel, so a cloud is brightest where it is nearest to the blast
	int count = int(U.lightCfg.x);
	for (int k = 0; k < 8; ++k)
	{
		if (k >= count) break;
		if (abs(float(k) - vParams.w) < 0.5) continue;		// the fire of this cloud is in its own emissive layer
		vec3 v = U.lightPos[k].xyz - vWorld;
		float dist = length(v) + 1e-3;
		vec3 d = v / dist;
		float rr = dist / max(U.lightPos[k].w, 1e-3);
		vec3 col = lightOnParticle(k, rr);
		vec3 c = vec3(dot(d, R), dot(d, Uy), -dot(d, N));
		vec3 pos = max(c, vec3(0.0)), neg = max(-c, vec3(0.0));
		for (int i = 0; i < 3; ++i) { wA[i] += col * pos[i] * pos[i]; wB[i] += col * neg[i] * neg[i]; }
	}
	vec3 lit = (wA * LA + wB * LB) * U.mat1.z;		// premultiplied: the maps are renders of the cloud over black

	float lum = dot(C.rgb, LUMA);
	vec3 chroma = C.a > 0.02 ? clamp(C.rgb / max(lum, 1e-4), 0.0, 3.0) : vec3(1.0);
	vec3 premult = lit * chroma * vTint.rgb * vTint.a;

	float fade = softFade(vParams.y);
	alpha = clamp(alpha, 0.0, 1.0);
	// Upper limit of a lit cloud's colour: 6 made every puff near the Particle Cannon's strike light one flat white disc (all its pixels at the
	// limit); the scene referred chain's shoulder grades what is far over sunlit white, so the limit only guards against overflow now.
	vec3 colour = min(premult / max(alpha, 1e-3), vec3(64.0));
	// look option "veil" (docs/LOOK.md, lightCfg.y; 0 = as authored): the cloud's cover is thinned, its fire is not
	float a = alpha * fade * (U.lightCfg.y > 0.0 ? U.lightCfg.y : 1.0);
	int debug = int(U.comp.w + 0.5);
	if (debug == 1) { outColor = vec4(encode(C.rgb), C.a * vTint.a * fade); return; }
	if (debug == 2) { outColor = vec4(vec3(0.5) * a, a); return; }
	vec3 under = colour * alpha + vec3(0.15) * (1.0 - alpha);
	vec3 rgb = encode(colour) * a + addEncoded(under, emissive * fade);
	if (any(isnan(rgb))) rgb = vec3(0.0);
	outColor = vec4(rgb, a);
}

// light on a simple lit sprite: the sun on its face, the sky, the event lights
vec3 spriteLight()
{
	vec3 N = normalize(cross(vRight, vUp));
	float ground = smoothstep(0.80, 0.95, abs(N.z));
	float sunTerm = mix(0.6, max(dot(vec3(0.0, 0.0, 1.0), normalize(U.sunDir.xyz)), 0.0), ground);
	vec3 lit = U.sunCol.rgb * PI * sunTerm * sunShadow(vWorld, 5.0) + (U.skyCol.rgb + U.gndCol.rgb) * 0.5 * PI * 0.65 * U.mat1.w;
	int count = int(U.lightCfg.x);
	for (int k = 0; k < 8; ++k)
	{
		if (k >= count) break;
		float rr = length(U.lightPos[k].xyz - vWorld) / max(U.lightPos[k].w, 1e-3);
		lit += lightOnParticle(k, rr);
	}
	return lit * U.mat1.z;
}

void sprite(bool additive)
{
	vec2 grid = U.mat0.yz;
	vec4 tex = textureGrad(t0, cellUv(vFrame.x, vUv), dFdx(vUv) / grid, dFdy(vUv) / grid);
	float fade = softFade(vParams.y);
	if (additive)
	{
		vec3 light = tex.rgb * vTint.rgb * (vParams.x * vTint.a * fade * U.gndCol.a);
		outColor = vec4(addEncoded(vec3(0.2), light), 0.0);
		return;
	}
	float a = clamp(tex.a * vTint.a, 0.0, 1.0) * fade;
	if (a < 0.002) discard;
	vec3 colour = tex.rgb * vTint.rgb;
	if (vParams.z > 0.0) colour *= spriteLight() * vParams.z;
	// a lit sprite next to a light far brighter than the sun (the nuke's blast light) must not reach the blend as inf or NaN
	colour = min(colour, vec3(60000.0));
	vec3 rgb = encode(colour) * a;
	if (any(isnan(rgb))) rgb = vec3(0.0);
	outColor = vec4(rgb, a);
}

// The shadow a cloud throws: its alpha, seen from the sun, laid on the ground under it. vFrame as for the flipbook, vParams.x strength.
void cloudShadow()
{
	vec2 grid = U.mat0.yz;
	bool mirror = vFrame.w > 0.5;
	vec2 uv = vUv;
	if (mirror) uv.x = 1.0 - uv.x;
	if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) discard;
	float f = clamp(vFrame.z, 0.0, 1.0);
	float a = mix(textureLod(t0, cellUv(vFrame.x, uv), 3.0).a, textureLod(t0, cellUv(vFrame.y, uv), 3.0).a, f) * vTint.a;
	// on what lies near the ground plane only: not on a wall or a hill far in front of or behind it
	float dz = abs(depthBehind());
	float near = 1.0 - smoothstep(25.0, 60.0, dz);
	float s = clamp(a * 1.4, 0.0, 1.0) * vParams.x * near;
	outColor = vec4(vec3(pow(1.0 - s, 1.0 / 2.2)), 1.0);
}

// microfacet highlight of the sun on a decal (GGX, as the terrain shader has it)
float ggx(float noh, float nol, float nov, float a2)
{
	float dd = noh * noh * (a2 - 1.0) + 1.0;
	float D = a2 / (PI * dd * dd);
	float vis = 0.5 / max(nol * sqrt(nov * nov * (1.0 - a2) + a2) + nov * sqrt(nol * nol * (1.0 - a2) + a2), 1e-4);
	return min(D * vis, 60.0);
}

// piecewise linear curves of the scar (assets\vfx\effects\ParticleCannon\source\pc_look.py, 'scar')
float curve10(float x, const float t[10], const float v[10])
{
	if (x <= t[0]) return v[0];
	for (int i = 0; i < 9; ++i)
		if (x < t[i + 1]) return mix(v[i], v[i + 1], (x - t[i]) / (t[i + 1] - t[i]));
	return v[9];
}
const float kCoolT[10] = float[](0.0, 0.3, 1.0, 2.0, 4.0, 7.0, 11.0, 16.0, 25.0, 40.0);
const float kCoolV[10] = float[](1.0, 0.90, 0.74, 0.62, 0.50, 0.40, 0.31, 0.23, 0.14, 0.06);
const float kMeltT[10] = float[](0.0, 0.15, 0.5, 1.0, 2.0, 3.5, 5.0, 7.0, 10.0, 25.0);
const float kMeltV[10] = float[](1.0, 0.90, 0.76, 0.64, 0.52, 0.42, 0.35, 0.29, 0.23, 0.08);
const float kCrackT[10] = float[](0.0, 0.5, 2.0, 4.0, 7.0, 10.0, 14.0, 20.0, 30.0, 45.0);
const float kCrackV[10] = float[](1.0, 0.85, 0.68, 0.58, 0.48, 0.41, 0.34, 0.27, 0.18, 0.05);

// Temperature (0..1) of a point of the scar: the melt skins over plate by plate (alpha of the emissive map is the rate of its plate), the
// cracks between the plates stay bright much longer, embers twinkle and die. vFrame: birth time, width of the beam when it passed.
float scarTemperature(vec4 em, float age, float width)
{
	float rate = 0.5 + 1.2 * em.a;
	float Tm = curve10(age * rate, kMeltT, kMeltV) * (0.30 + 0.70 * em.r) * smoothstep(0.02, 0.12, em.r);
	float Tc = curve10(age * (0.7 + 0.6 * em.a), kCrackT, kCrackV) * min(em.g * 1.25, 1.0);
	float tw = 0.75 + 0.25 * sin(age * 9.0 + vUv.x * 190.0 + vUv.y * 77.0);
	float Te = curve10(age * 2.5, kCoolT, kCoolV) * em.b * tw;
	return max(max(Tm, Tc), Te) * clamp(width / 0.5, 0.35, 1.0);
}

void decal(bool scar)
{
	vec4 base = texture(t0, vUv);
	float cover = clamp(base.a * vTint.a, 0.0, 1.0);
	vec3 emissive = vec3(0.0);
	if (scar)
	{
		float age = max(vParams.x - vFrame.x, 0.0);
		float width = vFrame.y;
		cover *= smoothstep(0.0, 0.18, age) * clamp(width / 0.12, 0.0, 1.0);
		// the ribbon ends softly at its sides whatever the texture holds there
		cover *= smoothstep(0.0, 0.06, vUv.y) * smoothstep(1.0, 0.94, vUv.y);
		float T = scarTemperature(texture(t3, vUv), age, width);
		emissive = textureLod(t4, vec2((clamp(T, 0.0, 1.0) * 255.0 + 0.5) / 256.0, 0.5), 0.0).rgb * smoothstep(0.0, 0.1, age) * vTint.a * U.gndCol.a
			* smoothstep(0.0, 0.06, vUv.y) * smoothstep(1.0, 0.94, vUv.y);
	}
	else if (U.mat1.y > 0.5)
		emissive = texture(t3, vUv).rgb * vParams.x * U.gndCol.a;
	if (cover < 0.003 && max(emissive.r, max(emissive.g, emissive.b)) < 0.003) discard;
	vec3 albedo = base.rgb * vTint.rgb;
	vec3 tn = texture(t1, vUv).xyz * 2.0 - 1.0;		// OpenGL convention: +Y is the top of the image, which is where vUp points
	float rough = clamp(texture(t2, vUv).r, 0.06, 1.0), occl = 1.0;
	if (!scar && U.mat0.w > 0.5)
	{
		// the texture set of a remake model (ground cards of ruins drawn on the terrain): normal X in alpha, Y in green; ORM
		vec4 nm = texture(t1, vUv), orm = texture(t2, vUv);
		tn = vec3(nm.a * 2.0 - 1.0, nm.g * 2.0 - 1.0, 0.0);
		tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));
		rough = clamp(orm.g, 0.06, 1.0);
		occl = orm.r;
	}
	vec3 T = normalize(vRight), Bt = normalize(vUp), Ng = normalize(cross(vRight, vUp));
	if (Ng.z < 0.0) Ng = -Ng;
	vec3 n = normalize(T * tn.x + Bt * tn.y + Ng * max(tn.z, 0.05));

	vec3 v = normalize(U.camPos.xyz - vWorld);
	vec3 l = normalize(U.sunDir.xyz);
	float nov = max(dot(n, v), 1e-3), nol = max(dot(n, l), 0.0);
	vec3 h = normalize(l + v);
	float a2 = rough * rough * rough * rough;
	float F = 0.04 + 0.96 * pow(1.0 - max(dot(v, h), 0.0), 5.0);
	// occlusion (decals of a recipe, vParams.z): soot and char swallow the sky light and the sun's sheen in their pores, as the 2003
	// marks multiplied the ground towards black; 0 = lit exactly like the terrain
	float soot = scar ? 0.0 : clamp(vParams.z, 0.0, 1.0);
	vec3 direct = (albedo * (1.0 - F) + vec3(ggx(max(dot(n, h), 0.0), nol, nov, a2) * F * PI) * (1.0 - soot)) * U.sunCol.rgb * nol;

	// last frame's screen space shadow and occlusion at this point, as the terrain under the decal reads them
	float sunVis = 1.0, aoScreen = 1.0, comp = 1.0;
	if (U.comp.x + U.comp.y > 0.5)
	{
		vec4 pc = U.prevVP * vec4(vWorld, 1.0);
		vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
		if (pc.w > 0.0 && q.x > 0.0 && q.x < 1.0 && q.y > 0.0 && q.y < 1.0)
		{
			vec2 suv = q * U.prevRect.zw + U.prevRect.xy;
			float vv = U.comp.x > 0.5 ? textureLod(prevVis, suv, 0.0).r : 1.0;
			aoScreen = U.comp.y > 0.5 ? textureLod(prevAo, suv, 0.0).r : 1.0;
			float st = max(U.comp.z, 0.05);
			sunVis = clamp((vv - (1.0 - st)) / st, 0.0, 1.0);
			comp = max(max(vv, 1.0 - st) * aoScreen, 0.08);
		}
	}
	vec3 irradiance = mix(U.gndCol.rgb, U.skyCol.rgb * 1.10, n.z * 0.5 + 0.5);
	vec3 ambient = albedo * irradiance * aoScreen * occl * (1.0 - soot);
	vec3 lin = direct * sunVis + ambient;
	vec3 disp = (encode(lin) * cover + addEncoded(lin * cover + vec3(0.15) * (1.0 - cover), emissive)) / comp;
	if (any(isnan(disp))) disp = vec3(0.0);
	// blended "source over" with premultiplied colour
	outColor = vec4(min(disp, vec3(12.0)), cover);
}

// smooth one dimensional noise in -1..1
float hash1(float n) { return fract(sin(n * 127.1) * 43758.5453) * 2.0 - 1.0; }
float nz1(float x, float seed)
{
	float i = floor(x), f = fract(x);
	f = f * f * (3.0 - 2.0 * f);
	return mix(hash1(i + seed * 57.0), hash1(i + 1.0 + seed * 57.0), f);
}

// The beam column, after assets\vfx\effects\ParticleCannon\source\pc_play.py (draw_column) and pc_look.py ('beam').
// vFrame: base of the column (xyz), radius. vTint: width scale, flow (+1 the pattern travels down, -1 up), lowest and highest visible
// height. vParams: gain, 1 = glow only, half width of the glow card, time. t0: tiling beam texture (r core filaments, g sheath, b helix,
// a energy packets), t1: glow profile across the column (tiles along it). vRight: tint of the sheath, helix, halo and glow.
void beam()
{
	vec3 O = U.camPos.xyz;
	vec3 D = normalize(vWorld - O);
	vec3 base = vFrame.xyz;
	float R = vFrame.w, w = vTint.x, flow = vTint.y, zLo = vTint.z, zHi = vTint.w;
	float gain = vParams.x, card = vParams.z, t = vParams.w;
	bool glowOnly = vParams.y > 0.5;
	vec3 hue = vRight;

	float ox = O.x - base.x, oy = O.y - base.y;
	float aa = max(D.x * D.x + D.y * D.y, 1e-6);
	float bq = ox * D.x + oy * D.y;
	float s0 = -bq / aa;
	if (s0 <= 0.0) discard;
	float b2 = max(ox * ox + oy * oy - bq * bq / aa, 0.0);
	float bs = sqrt(b2) * sign(ox * D.y - oy * D.x);
	float zc = O.z + s0 * D.z;

	// a plasma channel is not a ruler: the axis wanders, the radius pinches and swells (both travel with the flow), and the column
	// flares where it meets the ground
	float hz = max(zc - max(zLo, base.z), 0.0);
	float pin = smoothstep(3.0, 36.0, hz);
	float kink = R * pin * (0.28 * nz1(zc / 62.0 + flow * t * 1.3 + base.x * 0.01, 1.0) + 0.12 * nz1(zc / 23.0 + flow * t * 3.1, 2.0));
	bs -= kink; b2 = bs * bs;
	float rmod = 1.0 + 0.13 * nz1(zc / 38.0 + flow * t * 3.2, 3.0) + 0.07 * nz1(zc / 12.0 + flow * t * 6.0, 4.0);
	float flare = (flow > 0.0 ? 0.7 : 0.28) * exp(-hz / 9.0);
	float hmask = smoothstep(zLo - 1.0, zLo + 5.0, zc) * (1.0 - smoothstep(min(zHi - base.z, 380.0), min(zHi - base.z + 6.0, 500.0), zc - base.z));
	// what stands in front of the axis hides the column, softly
	float sceneD = texture(sceneDepth, gl_FragCoord.xy / U.depthParams.zw).r;
	float dmask = 1.0;
	if (sceneD < 0.99999)
	{
		float sceneRay = (U.depthParams.y / (sceneD + U.depthParams.x)) / max(dot(D, U.camFwd.xyz), 1e-3);
		dmask = clamp((sceneRay - s0) / 5.0, 0.0, 1.0);
	}
	// a column the camera stands in (or right beside) would fill the view with its glow: it fades out as the camera comes near
	float md = hmask * dmask * smoothstep(card * 0.9, card * 2.6, sqrt(ox * ox + oy * oy));
	if (md <= 0.0) discard;
	float fl = (1.0 + 0.07 * sin(6.2831853 * 13.0 * (t + base.y)) + 0.05 * nz1((t + base.y) * 31.0, 5.0)) * gain;

	// glow: in-scatter of the column's light in dusty air, denser near the ground
	float u = 0.5 + bs / (2.0 * card);
	float inside = (u > 0.0 && u < 1.0) ? 1.0 : 0.0;
	float gl = texture(t1, vec2(clamp(u, 0.0, 1.0), (zc + flow * t * 60.0) / 260.0)).r * inside;
	float haze = 0.5 + 0.5 * exp(-max(zc - base.z, 0.0) / 70.0);
	vec3 col = gl * haze * 0.75 * pow(max(w, 0.02), 0.7) * fl * vec3(0.12, 0.34, 1.0) * hue;
	float occ = gl * 0.07 * min(1.0, w * 2.0) * min(gain, 1.0);

	if (!glowOnly)
	{
		float sq = sqrt(aa);
		float packets = texture(t0, vec2(bs / (R * 2.0) * 0.5, (zc + flow * t * 270.0) / 210.0)).a;
		// per shell: chord through the cylinder and the angle and height of the near and the far hit
		#define SHELL(k, flareW) \
			float rs = R * k * rmod * (1.0 + flare * flareW); \
			float x2 = b2 / (rs * rs); \
			float ins = x2 < 1.0 ? 1.0 : 0.0; \
			float chord = sqrt(clamp(1.0 - x2, 0.0, 1.0)); \
			float ds = chord * rs / sq; \
			float sA = s0 - ds, sB = s0 + ds; \
			float thA = atan(oy + sA * D.y, ox + sA * D.x) / 6.2831853 + 0.5, zA = O.z + sA * D.z; \
			float thB = atan(oy + sB * D.y, ox + sB * D.x) / 6.2831853 + 0.5, zB = O.z + sB * D.z;
		{
			// core: overexposed rod of filaments
			SHELL(0.24, 0.0)
			float tex = texture(t0, vec2(thA + 0.03 * t, (zA + flow * t * 430.0) / 120.0)).r + 0.6 * texture(t0, vec2(thA * 2.0 - 0.05 * t, (zA + flow * t * 430.0 * 1.6) / 66.0)).r;
			col += ins * pow(chord, 1.6) * (0.30 + 0.9 * tex) * (0.45 + 1.3 * packets) * 26.0 * pow(max(w, 0.05), 0.35) * fl * vec3(0.55, 0.78, 1.0) * mix(vec3(1.0), hue, 0.5);
		}
		{
			// sheath: turbulent plasma travelling along the column, two layers at different speeds
			SHELL(0.64, 0.6)
			float acc = texture(t0, vec2(thA + 0.06 * t, (zA + flow * t * 150.0) / 95.0)).g + texture(t0, vec2(thB - 0.036 * t, (zB + flow * t * 108.0) / 95.0)).g;
			col += ins * pow(chord, 0.8) * acc * (0.45 + 0.9 * packets) * 8.5 * fl * vec3(0.07, 0.30, 1.0) * hue;
			occ += ins * chord * chord * 0.42;
		}
		{
			// helical filaments: front and back of the shell wind in opposite directions on screen
			SHELL(0.82, 0.8)
			float acc = texture(t0, vec2(thA + 0.33 * t, (zA + flow * t * 190.0) / 110.0)).b + 0.55 * texture(t0, vec2(thB + 0.33 * t, (zB + flow * t * 190.0) / 110.0)).b;
			col += ins * (0.35 + 0.65 * chord) * acc * 8.0 * (0.6 + 0.6 * packets) * fl * vec3(0.30, 0.62, 1.0) * hue;
		}
		{
			// halo: ionised air just outside the sheath
			SHELL(1.0, 1.0)
			col += ins * pow(chord, 1.1) * (0.55 + 0.7 * packets) * 1.7 * fl * vec3(0.08, 0.16, 1.0) * hue;
			occ += ins * chord * 0.25;
		}
		{
			SHELL(1.3, 1.0)
			col += ins * pow(chord, 2.2) * 0.7 * fl * vec3(0.06, 0.14, 1.0) * hue;
		}
	}
	float a = clamp(occ, 0.0, 0.9) * md;
	vec3 rgb = addEncoded(vec3(0.2) * (1.0 - a), col * md * U.gndCol.a);
	if (any(isnan(rgb))) rgb = vec3(0.0);
	outColor = vec4(rgb, a);
}

// Distortion (layer 2): the scene drawn so far, read at a bent position. vParams.x 0: a distortion sprite (t0: RG push direction, 0.5 = none,
// A mask); 1: a scrolling heat noise (t0 tiled: RG direction) under a soft mask of the quad, vFrame.xy tiling, z scroll speed, w offset.
// vTint.a: strength in world units (the push at this depth in pixels = strength x pixels per world unit, vRight.x from the vertex stage).
// Where the bent ray would land on something in front of the quad, the scene is not bent (no foreground bleeding into the haze).
void distortion()
{
	vec2 dir;
	float mask;
	if (vParams.x < 0.5)
	{
		vec4 s = texture(t0, vUv);
		dir = (s.rg - 0.5) * 2.0; mask = s.a;
	}
	else
	{
		float t = U.camPos.w;
		vec2 nuv = vUv * vFrame.xy + vec2(vFrame.w, t * vFrame.z);
		vec4 n1 = texture(t0, nuv);
		vec4 n2 = texture(t0, nuv * 1.9 + vec2(0.37, t * vFrame.z * 0.7));
		dir = (n1.rg - 0.5) * 2.0 + 0.6 * (n2.rg - 0.5) * 2.0;
		vec2 e = clamp(min(vUv, 1.0 - vUv) * 2.0, 0.0, 1.0);
		mask = smoothstep(0.0, 1.0, e.x) * smoothstep(0.0, 1.0, e.y);
	}
	vec2 px = dir * (mask * vTint.a * vRight.x * softFade(vParams.y));
	float l = length(px);
	if (l > 48.0) px *= 48.0 / l;
	vec2 here = gl_FragCoord.xy / U.depthParams.zw;
	vec2 there = here + px / U.depthParams.zw;
	if (texture(sceneDepth, there).r < gl_FragCoord.z) there = here;
	if (int(U.comp.w + 0.5) == 3) { outColor = vec4(vec3(0.5) + vec3(px * 0.05, 0.0), 1.0); return; }
	// The scene copy can hold infinities where an effect is brighter than half floats reach (the nuke's white-hot sphere): filtered,
	// those give NaN (inf times a zero weight), which the tone chain showed as a flat grey cap over the sphere. Take the nearest texel there.
	vec3 c = texture(prevVis, there).rgb;
	if (any(isnan(c)) || any(isinf(c)))
	{
		ivec2 size = textureSize(prevVis, 0);
		c = texelFetch(prevVis, clamp(ivec2(there * vec2(size)), ivec2(0), size - 1), 0).rgb;
	}
	outColor = vec4(c, 1.0);
}

void main()
{
	int kind = int(U.mat0.x + 0.5);
	if (kind == 7) { distortion(); return; }
	if (kind == 0) flipbook();
	else if (kind == 1) sprite(false);
	else if (kind == 2) sprite(true);
	else if (kind == 3) cloudShadow();
	else if (kind == 5) beam();
	else decal(kind == 6);
}
