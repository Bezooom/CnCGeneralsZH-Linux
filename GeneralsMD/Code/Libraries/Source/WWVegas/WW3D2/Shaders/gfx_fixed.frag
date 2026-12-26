#version 450
// Native Vulkan backend: fragment stage that stands in for the Direct3D 8 texture stage combiner (up to 4 stages) and the
// alpha test. Blending, depth and culling are pipeline state.

layout(std140, set = 0, binding = 0) uniform Draw
{
	mat4 wvp;
	vec4 viewport;
	vec4 textureFactor;
	uvec4 flags;
	vec4 alphaRef;
	uvec4 stage[8];
	mat4 world;            // for lighting: world space position and normal
	vec4 matDiffuse;
	vec4 matAmbient;
	vec4 matEmissive;
	vec4 sceneAmbient;
	uvec4 lightFlags;      // x: 1 = fixed-function lighting, y/z/w: diffuse / ambient / emissive material source (0 material, 1 vertex color)
	uvec4 lightInfo;       // x: number of lights in use
	vec4 lightDiffuse[4];
	vec4 lightAmbient[4];
	vec4 lightPosType[4];  // xyz: position, w: type (1 point, 2 spot, 3 directional)
	vec4 lightDirRange[4]; // xyz: direction, w: range
	vec4 lightAtten[4];    // attenuation 0, 1, 2
	mat4 worldView;        // camera space position and normal for texture coordinate generation
	mat4 texMatrix[8];     // texture transform of each stage (D3D row-major, read like wvp)
	uvec4 texGen[8];       // per stage: x = source (0 vertex set, 1 camera normal, 2 camera position, 3 reflection), y = vertex set, z = transform count (0 off), w = 1 projected
	vec4 pointParams;      // size, min size, max size, 1 when point sprites are on
	vec4 pointScale;       // attenuation A, B, C, 1 when scaling is on
	vec4 softA;            // soft particles: projection [2][2], [3][2], fade distance, mode (0 off, 1 fade alpha, 2 fade colour)
	vec4 softB;            // size in pixels of the depth image
	vec4 camPos;           // xyz: camera in world space, w: strength of the per pixel highlight (0 = off)
	vec4 relief;           // scorch marks: x strength of the relief lighting (0 = off), y crater depth as a part of the radius, zw: texel size of the height map
	vec4 reliefSun;        // xyz: direction towards the sun, w: ambient part of the light
	vec4 pbr;              // physically based shading: x: 1 = on, y: normal map (0 none, 1 RGB, 2 X in alpha and Y in green), z: 1 = emissive map, w: 1 = team mask
	vec4 pbrTeam;          // rgb: colour of the owning player (sRGB), a: 1 when there is one
	vec4 pbrSunDir;        // xyz: direction towards the sun, w: debug view
	vec4 pbrSunCol;        // rgb: sun light (linear), a: exposure
	vec4 pbrSky;           // rgb: sky light (linear), a: emissive gain
	vec4 pbrGround;        // rgb: light bounced off the ground (linear)
	mat4 pbrPrevVP;        // world space to the clip space of the previous frame
	vec4 pbrPrevRect;      // viewport of the 3D scene inside last frame's screen images: x, y, width, height as fractions
	vec4 pbrComp;          // x: 1 = last frame's sun visibility is bound, y: 1 = last frame's ambient occlusion is bound, z: shadow strength, w: 1 = remake mark
	vec4 pbrEnv;           // x: emissive level of the time of day (1 at night), y: snow cover (1 on snow maps), z: 1 = alpha to coverage, w: unused
	vec4 sceneJitter;      // xy: sub-pixel offset of this frame in clip space units (temporal anti-aliasing), 0 for everything that is not the 3D scene
	mat4 pbrShadowVP;      // world space to the clip space of the sun's shadow map (the one rendered last)
	vec4 pbrShadowParams;  // x: size of the shadow map in texels (0 = none bound), y: depth range, z: world size of the map
	// look options of the remake shading (docs/LOOK.md, GENERALS_LOOK); lookLight.w = 0: the shading is exactly the one without them
	vec4 lookMat;          // x: roughness exponent (1 = as authored), y: gain of the dielectric reflectance (1 = 0.04), z: clear coat weight, w: clear coat roughness
	vec4 lookLight;        // x: ambient (sky and ground) diffuse gain, y: ground bounce gain, z: reflected sky dome brightness as a share of the sun (0 = the map's two colour sky), w: 0 = off, else on and the exponent of the baked occlusion
	vec4 lookAlb;          // x: base colour saturation, y: base colour value contrast (around linear 0.18), z: team colour gain, w: sun gain on remake assets
	vec4 lookFill[4];      // the map's fill lights (object lights 1, 2): [0], [2] direction towards the light, [1], [3] linear colour (0 = none); [0].w: team colour floor, [1].w: highlight cap
	vec4 lookNight;        // x: soft limit of emissive light (0 = none), y: gain of the faint painted light at night, z: gain of the clear coat's sky reflection, w: gain of the mirrored ground
	vec4 constructClip;    // remake buildings under construction: x: 1 = active, y: maxZ (discard above), z: minZ (discard below), w: concrete/primer band thickness
#ifdef GFX_RT
	// third pass of the ray tracing (docs/RAYTRACING.md): traced reflections that read last frame's picture
	mat4 rtPrevVP;         // world space to last frame's clip space, the camera alone (pbrPrevVP also holds the model's own motion)
	vec4 rtCfg;            // x: reflection rays per pixel (0 = off), y: 1 = last frame's picture is bound, z: its texels per unit of size / distance, w: roughest surface that traces
	vec4 rtCfg2;           // x: gain of the traced reflection, y: least reflectance of smooth non-metals (window glass, glazed tile), z: least mirror weight worth a ray, w: frame number
#endif
} draw;

layout(set = 0, binding = 1) uniform sampler2D tex0;
layout(set = 0, binding = 2) uniform sampler2D tex1;
layout(set = 0, binding = 3) uniform sampler2D tex2;
layout(set = 0, binding = 4) uniform sampler2D tex3;
layout(set = 0, binding = 5) uniform sampler2D tex4;		// physically based draws: team colour mask
layout(set = 0, binding = 6) uniform sampler2D tex5;		// ... last frame's sun visibility (screen)
layout(set = 0, binding = 7) uniform sampler2D tex6;		// ... last frame's ambient occlusion (screen)
layout(set = 0, binding = 8) uniform sampler2D depthCopy;
#ifdef GFX_RT
#include "gfx_rt.glsl"
#endif

layout(location = 0) in vec4 vDiffuse;
layout(location = 1) in vec4 vUv[8];
layout(location = 9) in vec4 vWorldPos;
layout(location = 10) in vec3 vWorldNormal;
layout(location = 11) in vec4 vRawDiffuse;
layout(location = 0) out vec4 outColor;

// Direct3D 8 fixed-function lighting (same as the vertex shader's), evaluated per pixel with the interpolated normal.
// hl receives the sun highlight and rim light that go on top of the textured colour.
vec4 litPixel(vec3 worldPos, vec3 worldNormal, out vec3 hl)
{
	vec4 diffuse = draw.lightFlags.y != 0u ? vRawDiffuse : draw.matDiffuse;
	vec4 ambient = draw.lightFlags.z != 0u ? vRawDiffuse : draw.matAmbient;
	vec4 emissive = draw.lightFlags.w != 0u ? vRawDiffuse : draw.matEmissive;
	vec3 n = normalize(worldNormal);
	vec3 v = normalize(draw.camPos.xyz - worldPos);
	vec3 sum = draw.sceneAmbient.rgb * ambient.rgb;
	hl = vec3(0.0);
	for (uint i = 0u; i < draw.lightInfo.x && i < 4u; ++i)
	{
		vec3 l;
		float att = 1.0;
		if (draw.lightPosType[i].w > 2.5)
			l = -normalize(draw.lightDirRange[i].xyz);
		else
		{
			vec3 d = draw.lightPosType[i].xyz - worldPos;
			float dist = length(d);
			l = d / max(dist, 1e-5);
			float a = draw.lightAtten[i].x + draw.lightAtten[i].y * dist + draw.lightAtten[i].z * dist * dist;
			att = (dist <= draw.lightDirRange[i].w || draw.lightDirRange[i].w <= 0.0) ? 1.0 / max(a, 1e-5) : 0.0;
		}
		float ndl = max(dot(n, l), 0.0);
		sum += (draw.lightAmbient[i].rgb * ambient.rgb + draw.lightDiffuse[i].rgb * diffuse.rgb * ndl) * att;
		// soft highlight of the strongest directional light (the sun), only where the surface faces it
		if (i == 0u && ndl > 0.0)
		{
			vec3 h = normalize(l + v);
			float s = pow(max(dot(n, h), 0.0), 36.0);
			hl += draw.lightDiffuse[i].rgb * s * draw.camPos.w * smoothstep(0.0, 0.25, ndl);
		}
	}
	// rim light: a faint sky coloured edge on surfaces seen at a grazing angle, stronger on the side away from the sun
	float rim = pow(1.0 - clamp(dot(n, v), 0.0, 1.0), 3.0);
	hl += draw.sceneAmbient.rgb * rim * 0.35 * draw.camPos.w * 2.0;
	return vec4(clamp(emissive.rgb + sum, 0.0, 1.0), diffuse.a);
}

vec4 sampleStage(uint i, vec4 uv)
{
	vec2 c = (uv.w != 0.0 && uv.w != 1.0) ? uv.xy / uv.w : uv.xy;   // projective coordinates are rare, handled loosely
	if (i == 0u) return texture(tex0, c);
	if (i == 1u) return texture(tex1, c);
	if (i == 2u) return texture(tex2, c);
	return texture(tex3, c);
}

vec4 argument(uint code, vec4 current, vec4 tex, vec4 diffuse)
{
	uint a = code & 0xFu;
	vec4 v = diffuse;
	if (a == 1u) v = current;
	else if (a == 2u) v = tex;
	else if (a == 3u) v = draw.textureFactor;
	else if (a == 4u) v = vec4(0.0);          // specular is not carried by this backend yet
	if ((code & 0x10u) != 0u) v = vec4(1.0) - v;                 // complement
	if ((code & 0x20u) != 0u) v = vec4(v.a);                     // alpha replicate
	return v;
}

vec4 operate(uint op, vec4 a0, vec4 a1, vec4 a2, vec4 current, vec4 tex, vec4 diffuse)
{
	if (op == 2u) return a1;                                                 // select arg1
	if (op == 3u) return a2;                                                 // select arg2
	if (op == 4u) return a1 * a2;                                            // modulate
	if (op == 5u) return a1 * a2 * 2.0;                                      // modulate 2x
	if (op == 6u) return a1 * a2 * 4.0;                                      // modulate 4x
	if (op == 7u) return a1 + a2;                                            // add
	if (op == 8u) return a1 + a2 - 0.5;                                      // add signed
	if (op == 9u) return (a1 + a2 - 0.5) * 2.0;                              // add signed 2x
	if (op == 10u) return a1 - a2;                                           // subtract
	if (op == 11u) return a1 + a2 - a1 * a2;                                 // add smooth
	if (op == 12u) return mix(a2, a1, diffuse.a);                            // blend diffuse alpha
	if (op == 13u) return mix(a2, a1, tex.a);                                // blend texture alpha
	if (op == 14u) return mix(a2, a1, draw.textureFactor.a);                 // blend factor alpha
	if (op == 15u) return a1 + a2 * (1.0 - tex.a);                           // blend texture alpha, premultiplied
	if (op == 16u) return mix(a2, a1, current.a);                            // blend current alpha
	if (op == 17u) return vec4(a1.rgb * tex.rgb, a1.a);                      // premodulate (approximation)
	if (op == 18u) return vec4(a1.rgb + a1.a * a2.rgb, a1.a + a1.a * a2.a);  // modulate alpha, add color
	if (op == 19u) return vec4(a1.rgb * a2.rgb + a1.a, a1.a * a2.a);         // modulate color, add alpha
	if (op == 20u) return vec4((1.0 - a1.a) * a2.rgb + a1.rgb, a1.a * a2.a); // modulate inverse alpha, add color
	if (op == 21u) return vec4((1.0 - a1.rgb) * a2.rgb + a1.a, a1.a * a2.a); // modulate inverse color, add alpha
	if (op == 25u) return a0 + a1 * a2;                                      // multiply add
	if (op == 24u) { float d = 4.0 * dot(a1.rgb - 0.5, a2.rgb - 0.5); return vec4(d); } // dot product 3
	return a1 * a2;
}

// Scorch marks: the mark itself, plus a crater lit from the height map in stage 1 (bowl and rim). Written as one layer that is blended like the
// ordinary scorch draw: the relief shading becomes a black or light layer, and the mark goes over it.
void scorchRelief()
{
	vec2 uv = vUv[0].xy;
	vec4 mark = texture(tex0, uv);
	vec2 px = draw.relief.zw;
	vec2 s = max(fwidth(uv) * 0.75, px * 1.5);
	float hx = texture(tex1, uv + vec2(s.x, 0.0)).a - texture(tex1, uv - vec2(s.x, 0.0)).a;
	float hy = texture(tex1, uv + vec2(0.0, s.y)).a - texture(tex1, uv - vec2(0.0, s.y)).a;
	float h = texture(tex1, uv).a;
	// height 0..1 is -1..1 radii-fractions of the depth: dz/dX = dh/du * depth / 4 (the mark spans a quarter of the texture across twice its radius)
	float k = draw.relief.y * 2.0 * 0.25 * 0.5 / (2.0 * s.x);
	vec3 n = normalize(vec3(-hx * k, -hy * k * (s.x / s.y), 1.0));
	vec3 l = normalize(draw.reliefSun.xyz);
	float amb = draw.reliefSun.w;
	float gain = (amb + (1.0 - amb) * max(dot(n, l), 0.0)) / (amb + (1.0 - amb) * max(l.z, 0.0));
	float cavity = clamp((0.5 - h) * 2.0, 0.0, 1.0);                       // inside the bowl: darker
	gain *= 1.0 - 0.35 * cavity;
	float st = draw.relief.x;
	float ra = clamp((1.0 - gain) * st * 1.4, 0.0, 0.9);                    // shaded side and bowl: a dark layer
	float rl = clamp((gain - 1.0) * st * 0.9, 0.0, 0.6);                    // sunlit rim: a light layer
	vec3 relCol = ra > 0.0 ? vec3(0.0) : vec3(1.0, 0.93, 0.8);
	float relA = max(ra, rl);
	// the mark itself is lit by the relief as well (dark soot on the shaded side of the bowl, dusty highlights on the sunlit rim)
	float shade = clamp(gain, 0.3, 1.6);
	vec3 sc = mark.rgb * vDiffuse.rgb * shade + vec3(1.0, 0.93, 0.8) * vDiffuse.rgb * max(gain - 1.0, 0.0) * 0.45 * st * mark.a;
	float a = mark.a + relA * (1.0 - mark.a);
	vec3 c = a > 0.0001 ? (sc * mark.a + relCol * relA * (1.0 - mark.a)) / a : sc;
	outColor = vec4(clamp(c, 0.0, 1.0), clamp(a, 0.0, 1.0));
}

// Alpha test in the multisampled scene (alpha to coverage is on in the pipeline): the alpha is sharpened around the reference value over the
// width of one pixel and becomes the part of the pixel's samples that is covered, so a cut-out edge is as smooth as a polygon edge.
float alphaCoverage(float a)
{
	float c = clamp((a - draw.alphaRef.x) / max(fwidth(a), 1e-4) + 0.5, 0.0, 1.0);
	if (c <= 0.0) discard;
	return c;
}

// ---- Physically based shading of remake assets -----------------------------------------------------------------------------
// Texture set (docs/REMAKE_ASSETS.md): tex0 base colour (sRGB image, sampled in linear light), tex1 tangent space normal (OpenGL, +Y up),
// tex2 R ambient occlusion, G roughness, B metallic, tex3 emissive (sRGB), tex4 team colour mask.
// Light: the sun of the shadow map with the map's colours, a sky / ground environment derived from the map's ambient colour.
// The rest of the scene is display referred ("gamma space") and gets shadows and ambient occlusion multiplied in afterwards in screen space.
// So the result is encoded for display and divided by last frame's factors at this pixel: after the multiplication the sun light alone is
// shadowed, the ambient light alone is occluded and emissive light is untouched.

const float PBR_PI = 3.14159265;

// value noise in the plane, for the edge of the snow cover
float pbrHash(vec2 p)
{
	vec3 q = fract(vec3(p.xyx) * 0.1031);
	q += dot(q, q.yzx + 33.33);
	return fract((q.x + q.y) * q.z);
}

float pbrNoise(vec2 p)
{
	vec2 i = floor(p), f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(pbrHash(i), pbrHash(i + vec2(1.0, 0.0)), f.x), mix(pbrHash(i + vec2(0.0, 1.0)), pbrHash(i + vec2(1.0, 1.0)), f.x), f.y);
}

vec3 pbrEncode(vec3 c) { return pow(max(c, vec3(0.0)), vec3(1.0 / 2.2)); }

// Tangent frame from screen space derivatives (no tangents in the vertex format): columns are the directions of growing u and v, and the normal.
mat3 pbrCotangentFrame(vec3 n, vec3 p, vec2 uv)
{
	vec3 dp1 = dFdx(p), dp2 = dFdy(p);
	vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
	vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
	vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
	vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
	float invmax = inversesqrt(max(max(dot(t, t), dot(b, b)), 1e-20));
	return mat3(t * invmax, b * invmax, n);
}

// What a surface sees in direction d: sky above, sunlit ground below, the border blurred for rough surfaces. The sun's own highlight is analytic.
vec3 pbrEnvironment(vec3 d, float rough, vec3 sun)
{
	vec3 sky = draw.pbrSky.rgb;
	vec3 zenith = sky * vec3(0.72, 0.90, 1.22);
	vec3 horizon = sky * 1.55 + draw.pbrSunCol.rgb * 0.10;
	if (draw.lookLight.w > 0.5 && draw.lookLight.z > 0.0)
	{
		// look option "sky dome": what a glossy surface mirrors is a daylight sky, not the map's dim ambient colour. Its brightness is a share
		// of the sun's (a clear sky's zenith is about a fifth of a sunlit white surface; the hazy horizon brighter and paler), its colour
		// a desert sky's blue that pales towards the horizon. The ground half stays the sunlit ground of the map.
		float sunL = dot(draw.pbrSunCol.rgb, vec3(0.3, 0.5, 0.2));
		if (draw.lookFill[3].w > 0.5)
		{
			// Look D2: tint the daytime sky dome towards the map's sky and sun chromaticity so reflections cohere with the map
			vec3 sunChroma = sunL > 1e-4 ? draw.pbrSunCol.rgb / sunL : vec3(1.0);
			float skyL = max(dot(draw.pbrSky.rgb, vec3(0.3, 0.5, 0.2)), 1e-4);
			vec3 skyChroma = draw.pbrSky.rgb / skyL;
			zenith = sunL * draw.lookLight.z * mix(vec3(0.42, 0.62, 1.00), skyChroma, 0.45);
			horizon = sunL * draw.lookLight.z * mix(vec3(1.05, 1.08, 1.12), sunChroma, 0.55) + draw.pbrSunCol.rgb * 0.10;
		}
		else
		{
			zenith = sunL * draw.lookLight.z * vec3(0.38, 0.58, 1.00);
			horizon = sunL * draw.lookLight.z * vec3(1.05, 1.08, 1.12) + draw.pbrSunCol.rgb * 0.10;
		}
	}
	vec3 col = mix(horizon, zenith, pow(max(d.z, 0.0), mix(0.45, 1.0, rough)));
	col += draw.pbrSunCol.rgb * (0.30 * pow(max(dot(d, sun), 0.0), mix(40.0, 4.0, rough)));		// glow around the sun
	float blur = mix(0.04, 0.75, rough);
	// look option (lookNight.w): the sunlit ground that a side in shade mirrors, as the ground bounce of the look is turned down (lookLight.y);
	// at its full strength it lay as a brown veil over the paint of every side facing away from the sun and hid its camouflage
	vec3 ground = (draw.lookLight.w > 0.5 && draw.lookNight.w > 0.0) ? draw.pbrGround.rgb * draw.lookNight.w : draw.pbrGround.rgb;
	return mix(ground, col, smoothstep(-blur, blur, d.z));
}

// Pre-integrated specular response of the environment (Karis' approximation of the split sum table)
vec3 pbrEnvBrdf(vec3 f0, float rough, float nov)
{
	vec4 r = rough * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
	float a004 = min(r.x * r.x, exp2(-9.28 * nov)) * r.x + r.y;
	vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
	return f0 * ab.x + ab.y;
}

// Sun shadow of a physically based pixel, read from the shadow map itself (bound where the soft particles have their depth copy): sharp
// where a part touches the surface it shades, and right for every part however thin. The screen space shadow pass that serves the rest of
// the scene only has one depth per pixel and a wide filter. Offset along the normal against acne, 12 taps on a disk turned per pixel.
float pbrSunShadow(vec3 p, vec3 ng, vec3 l)
{
#ifdef GFX_RT
	// GENERALS_RT: 2x2 stratified rays over the sun's disk against this frame's TLAS, seeded by the advancing frame counter
	// (rtCfg2.w) so penumbras on remake models (runways, walls under trees) resolve cleanly without 1-ray binary stair-stepping.
	if (draw.pbrShadowParams.w > 0.0)
	{
		float dist = length(draw.camPos.xyz - p);
		vec3 o = p + ng * (0.03 + 0.0004 * dist);
		uint frame = uint(draw.rtCfg2.w + 0.5);
		float lit = 0.0;
		for (int i = 0; i < 4; ++i)
		{
			vec2 r = rtRand2(uvec3(uvec2(gl_FragCoord.xy), frame * 4u + uint(i)));
			vec2 xi = (vec2(float(i & 1), float(i >> 1)) + r) * 0.5;
			lit += rtVisible(o, rtSunDir(l, draw.pbrShadowParams.w, xi), 0.02, 3000.0);
		}
		return lit * 0.25;
	}
#endif
	float size = draw.pbrShadowParams.x;
	if (size < 1.0) return 1.0;
	float texelWorld = draw.pbrShadowParams.z / size;
	// slope scaled: a surface the sun grazes covers many texels of the map in depth and shadows itself in a dot pattern without it
	// (arms and shoulders of the infantry, whose parts are small and steep)
	float cosL = clamp(abs(dot(ng, l)), 0.05, 1.0);
	float slope = min(sqrt(1.0 - cosL * cosL) / cosL, 6.0);
	vec4 lc = draw.pbrShadowVP * vec4(p + ng * (texelWorld * (1.6 + 0.6 * slope)), 1.0);
	vec2 suv = vec2(lc.x * 0.5 + 0.5, 0.5 - lc.y * 0.5);
	if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0 || lc.z > 1.0) return 1.0;
	float zr = lc.z - (texelWorld * (1.0 + 1.2 * slope) + 0.05) / draw.pbrShadowParams.y;
	// The rotation of the taps changes with the frame's sub-pixel offset: the temporal pass then averages the noise of a partly shadowed
	// pixel instead of keeping it as a fixed dot pattern (small overlapping parts of infantry showed it in grazing sun).
	float frameTurn = fract(draw.sceneJitter.x * 7919.0 + draw.sceneJitter.y * 4073.0) * 6.2831853;
	float ang = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) + frameTurn;
	mat2 rot = mat2(cos(ang), sin(ang), -sin(ang), cos(ang));
	const vec2 disk[12] = vec2[](vec2(0.1, 0.2), vec2(-0.45, 0.12), vec2(0.38, -0.31), vec2(-0.12, -0.52), vec2(0.62, 0.21), vec2(-0.68, -0.18),
		vec2(0.22, 0.68), vec2(-0.31, 0.61), vec2(0.78, -0.35), vec2(-0.82, 0.31), vec2(0.05, -0.85), vec2(0.45, 0.58));
	float lit = 0.0;
	for (int i = 0; i < 12; ++i)
		lit += texture(depthCopy, suv + rot * disk[i] * (1.7 / size)).r < zr ? 0.0 : 1.0;
	return lit / 12.0;
}

#ifdef GFX_RT
RtView pbrRtView()
{
	RtView V;
	V.prevVP = draw.rtPrevVP; V.prevRect = draw.pbrPrevRect;
	V.sunDir = normalize(draw.pbrSunDir.xyz); V.sunCol = draw.pbrSunCol.rgb; V.sky = draw.pbrSky.rgb;
	V.ground = (draw.lookLight.w > 0.5 && draw.lookNight.w > 0.0) ? draw.pbrGround.rgb * draw.lookNight.w : draw.pbrGround.rgb;
	V.exposure = draw.pbrSunCol.a; V.histOn = draw.rtCfg.y; V.pixScale = draw.rtCfg.z;
	V.skyShare = draw.lookLight.w > 0.5 ? draw.lookLight.z : 0.0;
	return V;
}
#endif

void pbrMain()
{
	// Derivatives come from the values at the pixel centre. What is shaded is taken at the centroid of the covered samples, so that a pixel
	// a thin part only touches (multisampling) does not read texels, positions and normals from beside the part.
	vec2 uv0 = vUv[0].xy;
	vec2 dux = dFdx(uv0), duy = dFdy(uv0);
	vec2 uv = interpolateAtCentroid(vUv[0]).xy;
	vec4 base = textureGrad(tex0, uv, dux, duy);
	if (draw.pbrEnv.z > 0.5)
		base.a = alphaCoverage(base.a);
	else if (draw.flags.w != 0u)
	{
		float a = base.a, ref = draw.alphaRef.x;
		uint f = draw.flags.z;
		bool pass = true;
		if (f == 1u) pass = false;
		else if (f == 2u) pass = a < ref;
		else if (f == 3u) pass = a == ref;
		else if (f == 4u) pass = a <= ref;
		else if (f == 5u) pass = a > ref;
		else if (f == 6u) pass = a != ref;
		else if (f == 7u) pass = a >= ref;
		if (!pass) discard;
	}
	vec3 albedo = base.rgb;
	float baseLum = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
	vec3 orm = textureGrad(tex2, uv, dux, duy).rgb;
	float aoMap = orm.r, rough = clamp(orm.g, 0.045, 1.0), metal = orm.b;
	float mask = draw.pbr.w > 0.5 ? textureGrad(tex4, uv, dux, duy).r : 0.0;
	const bool look = draw.lookLight.w > 0.5;
	float roughAuthored = rough;
	if (look)
	{
		// look options (docs/LOOK.md), applied to every remake material the same way, so no asset has to be baked again:
		// base colour saturation and value contrast around linear 0.18 (a mid grey), clamped below white paint; roughness remapped by an
		// exponent (> 1: what is already fairly smooth gets glossier, the roughest stays matte)
		float lum = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
		albedo = max(mix(vec3(lum), albedo, draw.lookAlb.x), vec3(0.0));
		albedo *= pow(max(lum, 1e-4) / 0.18, draw.lookAlb.y - 1.0);
		albedo = min(albedo, vec3(0.90));
		rough = clamp(pow(rough, draw.lookMat.x), 0.045, 1.0);
		aoMap = pow(aoMap, draw.lookLight.w);		// deeper crevices and contact darks
	}
	// team colour: the base colour under the mask is neutral paint of linear 0.8 with its wear; the owner's colour replaces the neutral tone
	if (draw.pbrTeam.a > 0.5)
	{
		vec3 teamLin = pow(draw.pbrTeam.rgb, vec3(2.2));
		const bool integratedTeam = look && draw.lookFill[3].w > 0.5;
		vec3 paint;
		if (integratedTeam)
		{
			// Look D2 integrated team paint: multiply owner colour by scalar underlying paint luminance (before albValue/albSat),
			// so tan/olive under-paint never shifts yellow towards lime and rivets, dust and edge wear stay intact.
			paint = baseLum * teamLin * 1.25 * draw.lookAlb.z;
			if (draw.lookFill[0].w > 0.0)
			{
				vec3 clean = 0.65 * teamLin * 1.25 * draw.lookAlb.z;
				paint = mix(paint, max(paint, clean * smoothstep(0.02, 0.25, baseLum)), draw.lookFill[0].w);
				mask = mix(mask, smoothstep(0.05, 0.60, mask), draw.lookFill[0].w);
			}
		}
		else
		{
			paint = albedo * teamLin * 1.25 * (look ? draw.lookAlb.z : 1.0);
			// look option "team floor": the owner's colour is not lost under wear and dust; the paint is taken towards the clean colour
			// (neutral paint 0.8 times the owner's colour, times the team gain), keeping the darkest wear
			if (look && draw.lookFill[0].w > 0.0)
			{
				vec3 clean = 0.8 * teamLin * 1.25 * draw.lookAlb.z;
				paint = mix(paint, max(paint, clean * smoothstep(0.02, 0.25, dot(albedo, vec3(0.2126, 0.7152, 0.0722)))), draw.lookFill[0].w);
				mask = mix(mask, smoothstep(0.05, 0.60, mask), draw.lookFill[0].w);		// a partly masked texel (worn paint) still reads as the owner's
			}
		}
		// look option (lookFill[2].w): a paint is never as light as its pigment's full colour. With full masks and the team gain the
		// light owner's colours (yellow, cyan, green) reached albedo 0.95 in two channels and their sunlit panels clipped flat; their
		// luminance rolls off towards the limit (the hue and the dark colours - red, blue, purple - are untouched).
		if (look && draw.lookFill[2].w > 0.0)
		{
			float pl = dot(paint, vec3(0.2126, 0.7152, 0.0722)), lim = draw.lookFill[2].w, lk = (integratedTeam ? 0.55 : 0.60) * lim;
			if (pl > lk)
				paint *= (lk + (pl - lk) / (1.0 + (pl - lk) / (lim - lk))) / pl;
		}
		albedo = mix(albedo, paint, mask);
	}
	if (look) albedo = min(albedo, vec3(0.95));

	vec3 p0 = vWorldPos.xyz;
	vec3 p = interpolateAtCentroid(vWorldPos).xyz;
	vec3 v = normalize(draw.camPos.xyz - p);
	vec3 ng = normalize(interpolateAtCentroid(vWorldNormal));
	// Two sided meshes, mirrored views and this engine's winding all end up here: the face normal from the screen space derivatives, turned
	// towards the viewer, says which side of the surface is being looked at, and the interpolated normal is put on that side.
	vec3 fn = cross(dFdx(p0), dFdy(p0));
	if (dot(fn, v) < 0.0) fn = -fn;
	if (dot(ng, fn) < 0.0) ng = -ng;
	vec3 n = ng;
	int debug = int(draw.pbrSunDir.w + 0.5);
	if (draw.pbr.y > 0.5)
	{
		vec3 tn;
		if (draw.pbr.y > 1.5)
		{
			vec4 s = textureGrad(tex1, uv, dux, duy);
			tn.xy = vec2(s.a, s.g) * 2.0 - 1.0;
			tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));
		}
		else
			tn = textureGrad(tex1, uv, dux, duy).xyz * 2.0 - 1.0;
		// the map is OpenGL style (+Y towards the top of the image) and v grows towards the bottom of the image
		if (debug != 10) tn.y = -tn.y;
		n = normalize(pbrCotangentFrame(ng, p0, uv0) * tn);
	}
	// Snow maps: fresh snow lies on what faces up. The cover follows the shaded normal (so ribs and pipes get their caps), breaks up along
	// a noise edge and is absent on glowing parts. Under it the surface is matte, white and soft.
	vec3 emissiveMap = draw.pbr.z > 0.5 ? textureGrad(tex3, uv, dux, duy).rgb : vec3(0.0);
	// The emissive map is the asset at night: lamps, lit windows, and the light those lamps throw on the ground and walls around them
	// (assets may bake that in). By day the lamps are off: only what glows strongly (screens, beacons, a reactor) is kept, the soft
	// light around it is not, or a yard under its lamps would be washed out in sunlight.
	float glow = max(emissiveMap.r, max(emissiveMap.g, emissiveMap.b));
	emissiveMap *= mix(1.0, smoothstep(0.30, 0.65, glow), clamp((1.0 - draw.pbrEnv.x) / 0.7, 0.0, 1.0));
	float snow = 0.0;
	if (draw.pbrEnv.y > 0.0)
	{
		// Not a white sheet over everything that faces up: snow has slid off and been blown away in patches (a slow noise takes about
		// a third of it away entirely), and it only settles on what is close to level.
		float up = mix(ng.z, n.z, 0.6);
		float edge = pbrNoise(p.xy * 0.45) * 0.6 + pbrNoise(p.xy * 1.9 + 17.0) * 0.4;
		float patches = smoothstep(0.30, 0.55, pbrNoise(p.xy * 0.11 + 5.0) * 0.7 + edge * 0.3);
		snow = smoothstep(0.62, 0.90, up + (edge - 0.5) * 0.40) * patches * draw.pbrEnv.y;
		snow *= 1.0 - smoothstep(0.45, 0.85, glow);		// none on the lamps themselves; the light they throw does not melt it
		albedo = mix(albedo, vec3(0.50, 0.53, 0.58), snow);		// with the exposure of this path sunlit snow lands just below white, like the snow of the terrain
		rough = mix(rough, 0.82, snow);
		metal *= 1.0 - snow;
		aoMap = mix(aoMap, max(aoMap, 0.80), snow);
		n = normalize(mix(n, ng, snow * 0.75));
	}
	if (draw.constructClip.x > 0.5)
	{
		// Under construction: keep interior windows / screens unlit; paint a bare-concrete / primer band just below the rising cut plane.
		emissiveMap = vec3(0.0);
		if (draw.constructClip.w > 0.0)
		{
			float distFromCut = max(draw.constructClip.y - p.z, 0.0);
			float cutNoise = (pbrNoise(p.xy * 0.45) - 0.5) * 0.45 * draw.constructClip.w;
			float bandT = 1.0 - smoothstep(0.0, draw.constructClip.w, max(distFromCut + cutNoise, 0.0));
			float lip = mix(0.76, 1.0, smoothstep(0.0, 0.35, distFromCut));
			vec3 rawConcrete = vec3(0.32, 0.31, 0.28) * lip;
			albedo = mix(albedo, rawConcrete, bandT * 0.88);
			rough = mix(rough, 0.88, bandT);
			roughAuthored = mix(roughAuthored, 0.98, bandT);
			metal *= 1.0 - bandT;
			aoMap = mix(aoMap, max(aoMap, 0.55), bandT);
			snow *= 1.0 - bandT;
		}
	}
	vec3 l = normalize(draw.pbrSunDir.xyz);
	float nov = max(dot(n, v), 1e-3);
	float nol = max(dot(n, l), 0.0);
	// the sun cannot light a face that points away from it, whatever the normal map says
	nol *= smoothstep(-0.10, 0.05, dot(ng, l));

	// roughness is raised where the normal changes faster than the pixel grid can show (thin rails, corrugation, far away): no sparkling
	// Parts thinner than a pixel (rails, lattice members, cables) turn their whole circumference to the viewer inside one pixel: there the
	// highlight is spread wide and the sun light wraps around, which is what the average over such a part looks like.
	vec3 dnx = dFdx(n), dny = dFdy(n);
	float nvar = dot(dnx, dnx) + dot(dny, dny);
	vec3 dgx = dFdx(ng), dgy = dFdy(ng);		// the geometry alone: detail of the normal map must not flatten a wall
	float thin = smoothstep(0.25, 1.6, dot(dgx, dgx) + dot(dgy, dgy));
	float a = rough * rough;
	float a2 = clamp(a * a + min(0.5 * nvar, 0.45), 1e-5, 1.0);
	float roughF = sqrt(sqrt(a2));
	nol = mix(nol, clamp((dot(n, l) + 0.6) / 1.6, 0.0, 1.0) * 0.75, thin * 0.8);

	vec3 f0 = mix(vec3(look ? 0.04 * draw.lookMat.y : 0.04), albedo, metal);
#ifdef GFX_RT
	// third pass: what is authored smooth and not metal (window glass, glazed tile, solar cells, polished stone) mirrors more than bare
	// 4 %: architectural glass is coated, glaze and cells are layered. Only with traced reflections (there is something to mirror then).
	if (draw.rtCfg.x > 0.5 && draw.rtCfg2.y > 0.0)
		f0 = max(f0, vec3(draw.rtCfg2.y * (1.0 - smoothstep(0.12, 0.32, roughAuthored)) * (1.0 - metal)));
#endif
	vec3 diffuseColor = albedo * (1.0 - metal);
	vec3 sunCol = look ? draw.pbrSunCol.rgb * draw.lookAlb.w : draw.pbrSunCol.rgb;

	// sun: GGX with height correlated visibility, Schlick fresnel, diffuse scaled by what the surface does not reflect
	vec3 h = normalize(l + v);
	float noh = max(dot(n, h), 0.0), voh = max(dot(v, h), 0.0);
	float dd = noh * noh * (a2 - 1.0) + 1.0;
	float D = a2 / (PBR_PI * dd * dd);
	float vis = 0.5 / max(nol * sqrt(nov * nov * (1.0 - a2) + a2) + nov * sqrt(nol * nol * (1.0 - a2) + a2), 1e-4);
	vec3 F = f0 + (1.0 - f0) * pow(1.0 - voh, 5.0);
	// light values are "what a white diffuse surface shows": diffuse = colour * light, specular = brdf * pi * light
	vec3 directDiffuse = diffuseColor * (1.0 - F) * sunCol * nol;
	vec3 directSpecular = min(D * vis, 60.0) * F * PBR_PI * sunCol * nol;
	// look option "clear coat": painted and lacquered surfaces (not metal, not snow) carry a thin glossy layer over their paint, as armour
	// paint, car lacquer and glass do. Its weight follows the authored roughness (worn, dusty, rough parts get little of it); it has its
	// own sharper highlight and mirrors the sky, and the paint under it gets what the layer lets through.
	float coat = 0.0;
	float coatA2 = 1.0, coatNov = nov;
	vec3 coatSpecular = vec3(0.0);
	float coatF = 0.0;
	if (look && draw.lookMat.z > 0.0)
	{
		coat = draw.lookMat.z * smoothstep(0.97, 0.55, roughAuthored) * (1.0 - metal) * (1.0 - snow);
		float ca = draw.lookMat.w * draw.lookMat.w;
		coatA2 = clamp(ca * ca + min(0.5 * nvar, 0.45), 1e-5, 1.0);
		float cdd = noh * noh * (coatA2 - 1.0) + 1.0;
		float cD = coatA2 / (PBR_PI * cdd * cdd);
		float cvis = 0.5 / max(nol * sqrt(nov * nov * (1.0 - coatA2) + coatA2) + nov * sqrt(nol * nol * (1.0 - coatA2) + coatA2), 1e-4);
		coatF = 0.04 + 0.96 * pow(1.0 - voh, 5.0);
		coatSpecular = vec3(min(cD * cvis, 60.0) * coatF * PBR_PI * coat * nol) * sunCol;
		directDiffuse *= 1.0 - coatF * coat;
		directSpecular *= 1.0 - coatF * coat;
	}
	directSpecular += coatSpecular;
	// look option "highlight cap" (lookFill[1].w, in units of the sun on a white surface): the sun's mirror image in a smooth flat panel
	// (a gun-house roof, a hatch) covers the whole panel at once and, with the glossier roughness of the look, reaches 10 - 20 times sunlit
	// white: the panel clips to a flat white sheet. Above half the cap the highlight rolls off towards the cap (slope 1 at the knee, so a
	// glint keeps its shape and colour); below it nothing changes.
	if (look && draw.lookFill[1].w > 0.0)
	{
		float sunRef = max(dot(sunCol, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
		float s = dot(directSpecular, vec3(0.2126, 0.7152, 0.0722)) / sunRef;
		float cap = draw.lookFill[1].w, knee = 0.5 * cap;
		if (s > knee)
			directSpecular *= (knee + (s - knee) / (1.0 + (s - knee) / (cap - knee))) / s;
	}
	vec3 direct = directDiffuse + directSpecular;
	// look option "fill": the map's second and third object lights, which the 2003 art has always been lit by (they are what keeps the
	// sides of a building that face away from the sun from going flat). No shadow (they never had one), the baked occlusion applies.
	vec3 fillLight = vec3(0.0);
	if (look)
		for (int k = 0; k < 2; ++k)
		{
			vec3 fc = draw.lookFill[2 * k + 1].rgb * draw.lookAlb.w;
			if (max(fc.r, max(fc.g, fc.b)) <= 0.0) continue;
			vec3 lf = normalize(draw.lookFill[2 * k].xyz);
			float nlf = max(dot(n, lf), 0.0) * smoothstep(-0.10, 0.05, dot(ng, lf));
			vec3 hf = normalize(lf + v);
			float nhf = max(dot(n, hf), 0.0), vhf = max(dot(v, hf), 0.0);
			float df = nhf * nhf * (a2 - 1.0) + 1.0;
			float Df = a2 / (PBR_PI * df * df);
			float visf = 0.5 / max(nlf * sqrt(nov * nov * (1.0 - a2) + a2) + nov * sqrt(nlf * nlf * (1.0 - a2) + a2), 1e-4);
			vec3 Ff = f0 + (1.0 - f0) * pow(1.0 - vhf, 5.0);
			fillLight += (diffuseColor * (1.0 - Ff) + min(Df * visf, 60.0) * Ff * PBR_PI) * fc * nlf * aoMap;
		}

	// last frame's screen space factors at this point (reprojected with last frame's camera)
	float sunVis = 1.0, aoScreen = 1.0, comp = 1.0;
	if (draw.pbrComp.x + draw.pbrComp.y > 0.5)
	{
		vec4 pc = draw.pbrPrevVP * vec4(p, 1.0);
		vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
		if (pc.w > 0.0 && q.x > 0.0 && q.x < 1.0 && q.y > 0.0 && q.y < 1.0)
		{
			vec2 suv = q * draw.pbrPrevRect.zw + draw.pbrPrevRect.xy;
			float vv = draw.pbrComp.x > 0.5 ? texture(tex5, suv).r : 1.0;
			aoScreen = draw.pbrComp.y > 0.5 ? texture(tex6, suv).r : 1.0;
			float st = max(draw.pbrComp.z, 0.05);
			sunVis = clamp((vv - (1.0 - st)) / st, 0.0, 1.0);
			// Only the darkening an object's shadow can cause is divided out. Cloud shadows go darker than that, and the remainder
			// stays in the result: under a cloud the asset dims with the terrain around it instead of standing out.
			comp = max(max(vv, 1.0 - st) * aoScreen, 0.08);
		}
	}

	if (nol > 0.0)
		sunVis = min(sunVis, pbrSunShadow(p, ng, l));

	// sky and ground: diffuse from the hemisphere around the normal, specular from the reflected direction; occlusion acts on these only
	float ao = aoMap * aoScreen;
	vec3 skyAvg = draw.pbrSky.rgb * 1.10;
	vec3 irradiance = mix(draw.pbrGround.rgb * (look ? draw.lookLight.y : 1.0), skyAvg, n.z * 0.5 + 0.5);
#ifdef GFX_RT
	vec3 irradianceAnalytic = irradiance;		// what the night relight assumes this point had (see rtShare below)
	// GENERALS_RT=3: the light that reaches this point from around it is traced, one bounce: rays over the hemisphere of the normal; where one
	// hits a surface, that surface's base colour times the sun light it gets (a second ray towards the sun) and a share of the sky; where it
	// hits nothing, the sky. The traced value already holds the occlusion of the surroundings, so the screen space occlusion is not applied.
	bool traced = false;
	// GENERALS_RT=4 (default since the second pass): the bounce traced at half resolution and filtered over space and time (gfx_vk_rt_post.inl,
	// RtGiPasses), last frame's result at this point (low four bits of pbrGround.w = 15)
	if ((int(draw.pbrGround.w + 0.5) & 15) == 15 && draw.pbrShadowParams.w > 0.0 && draw.pbrComp.x + draw.pbrComp.y > 0.5)
	{
		vec4 pcg = draw.pbrPrevVP * vec4(p, 1.0);
		vec2 qg = vec2(pcg.x / pcg.w * 0.5 + 0.5, 0.5 - pcg.y / pcg.w * 0.5);
		if (pcg.w > 0.0 && qg.x > 0.0 && qg.x < 1.0 && qg.y > 0.0 && qg.y < 1.0)
		{
			vec4 gi = textureLod(rtGi, qg * draw.pbrPrevRect.zw + draw.pbrPrevRect.xy, 0.0);
			if (gi.a > 0.5) { irradiance = gi.rgb; traced = true; }
		}
	}
	else if ((int(draw.pbrGround.w + 0.5) & 15) > 0 && draw.pbrShadowParams.w > 0.0)
	{
		int nr = int(draw.pbrGround.w + 0.5) & 15;
		vec3 sum = vec3(0.0);
		uvec3 seed0 = uvec3(uvec2(gl_FragCoord.xy), (floatBitsToUint(draw.sceneJitter.x) ^ (floatBitsToUint(draw.sceneJitter.y) * 747796405u)) + 977u);
		float dist = length(draw.camPos.xyz - p);
		vec3 o = p + ng * (0.03 + 0.0004 * dist);
		for (int i = 0; i < 8; ++i)
		{
			if (i >= nr) break;
			vec3 d = rtCosineDir(n, rtRand2(seed0 + uvec3(0u, 0u, uint(i) * 131u)));
			if (dot(d, ng) < 0.0) d = reflect(d, ng);
			float t; vec3 hn, alb;
			if (rtHitSurface(o, d, 0.02, 120.0, t, hn, alb))
			{
				vec3 hp = o + d * t + hn * 0.05;
				float ndl = max(dot(hn, l), 0.0);
				float sv = ndl > 0.0 ? rtVisible(hp, l, 0.02, 3000.0) : 0.0;
				sum += alb * (draw.pbrSunCol.rgb * ndl * sv + skyAvg * (0.35 + 0.35 * hn.z));
			}
			else
				sum += d.z > 0.0 ? skyAvg : draw.pbrGround.rgb;
		}
		irradiance = sum / float(nr);
		traced = true;
	}
#endif
	vec3 envF = pbrEnvBrdf(f0, roughF, nov);
	float specOcc = clamp(pow(nov + ao, exp2(-16.0 * roughF - 1.0)) - 1.0 + ao, 0.0, 1.0);
	vec3 r = reflect(-v, n);
	vec3 rMirror = r;
	r = normalize(mix(r, n, roughF * roughF * 0.6));		// rough surfaces reflect towards the normal
#ifdef GFX_RT
	float aoDiffuse = traced ? aoMap : ao;
	vec3 ambientDiffuse = diffuseColor * irradiance * aoDiffuse * (1.0 - max(envF.r, max(envF.g, envF.b)) * (1.0 - metal));
#else
	vec3 ambientDiffuse = diffuseColor * irradiance * ao * (1.0 - max(envF.r, max(envF.g, envF.b)) * (1.0 - metal));
#endif
#ifdef GFX_RT
	vec3 envSpec = pbrEnvironment(r, roughF, l);
	// Reflections, traced (third pass). One ray per pixel along the mirror direction stands for the whole cone of the surface's roughness:
	// what it brings back is last frame's finished picture at the hit (rtRadiance), read at a blur level that fits the cone at that
	// distance, so glass is sharp, paint is a soft blur and nothing is grainy. The same ray serves the clear coat (its own, lower
	// roughness) and the surface under it. More rays (rtCfg.x > 1) are spread inside the cone and narrow the blur each one reads.
	// What was traced is not occluded again by the screen space factors: the ray saw what is there.
	vec3 rtCoatRefl = vec3(0.0);
	float rtBaseW = 0.0, rtCoatW = 0.0;
	float coatRough = sqrt(sqrt(coatA2));
	if (draw.rtCfg.x > 0.5 && draw.pbrShadowParams.w > 0.0)
	{
		float wBase = 1.0 - smoothstep(draw.rtCfg.w * 0.75, draw.rtCfg.w, roughF);
		float wCoat = coat > 0.0 ? 1.0 - smoothstep(draw.rtCfg.w * 0.75, draw.rtCfg.w, coatRough) : 0.0;
		// A ray only where its image would show: the share of the mirrored light this pixel returns (the paint of a tank seen from above
		// mirrors 2 to 4 % through its coat, which nobody sees; glass, glaze, metal and anything at a grazing angle mirror far more).
		// Below rtCfg2.z the analytic sky stays, with a soft transition.
		float mirrorShare = max(envF.r, max(envF.g, envF.b)) * wBase + (coat > 0.0 ? pbrEnvBrdf(vec3(0.04), coatRough, nov).r * coat * wCoat : 0.0);
		float worth = smoothstep(draw.rtCfg2.z, draw.rtCfg2.z * 2.0 + 1e-4, mirrorShare);
		wBase *= worth; wCoat *= worth;
		if (wBase + wCoat > 0.0)
		{
			RtView V = pbrRtView();
			vec3 rd = rMirror;
			if (dot(rd, ng) < 0.02) rd = normalize(rd - ng * (dot(rd, ng) - 0.02));		// a normal map may turn it into the surface
			float distR = length(draw.camPos.xyz - p);
			vec3 oR = p + ng * (0.04 + 0.0005 * distR);
			float coneBase = roughF * roughF * 0.9, coneCoat = coatRough * coatRough * 0.9;
			float coneRay = wCoat > 0.0 ? min(coneBase, coneCoat) : coneBase;
			int nr = int(draw.rtCfg.x + 0.5);
			vec3 sumBase = vec3(0.0), sumCoat = vec3(0.0);
			uvec3 seedR = uvec3(uvec2(gl_FragCoord.xy), uint(draw.rtCfg2.w) * 16u + 4099u);
			for (int k = 0; k < 8; ++k)
			{
				if (k >= nr) break;
				vec3 dk = rd;
				float shrink = 1.0;
				if (nr > 1)
				{
					dk = rtSunDir(rd, coneRay * 0.7, rtRand2(seedR + uvec3(0u, 0u, uint(k))));
					if (dot(dk, ng) < 0.02) dk = rd;
					shrink = 0.6;
				}
				float t;
				vec3 hn, alb;
				if (!rtHitSurfaceLod(oR, dk, 0.02, 1500.0, 2.0, t, hn, alb))
				{
					sumBase += rtSky(dk, V, roughF);
					sumCoat += rtSky(dk, V, coatRough);
					continue;
				}
				vec3 hp = oR + dk * t;
				vec3 lb, lc;
				if (rtSceneAt(hp, coneBase * shrink * t, V, lb))
				{
					sumBase += lb;
					if (wCoat > 0.0) { rtSceneAt(hp, coneCoat * shrink * t, V, lc); sumCoat += lc; }
				}
				else
				{
					float ndlh = max(dot(hn, l), 0.0);
					float svh = ndlh > 0.0 ? rtVisible(hp + hn * 0.05, l, 0.02, 3000.0) : 0.0;
					vec3 hl = alb * (draw.pbrSunCol.rgb * (ndlh * svh) + skyAvg * (0.35 + 0.35 * hn.z));
					sumBase += hl; sumCoat += hl;
				}
			}
			float inv = 1.0 / float(max(nr, 1));
			envSpec = mix(envSpec, sumBase * inv * draw.rtCfg2.x, wBase);
			rtCoatRefl = sumCoat * inv * draw.rtCfg2.x;
			rtBaseW = wBase; rtCoatW = wCoat;
		}
	}
	vec3 ambientSpecular = envSpec * envF * mix(specOcc, 1.0, rtBaseW);
#else
	vec3 ambientSpecular = pbrEnvironment(r, roughF, l) * envF * specOcc;
#endif
	if (look)
	{
		ambientDiffuse *= draw.lookLight.x;
		if (coat > 0.0)
		{
			// the clear coat mirrors the sky with its own (low) roughness, occluded like the rest
			float cr = sqrt(sqrt(coatA2));
			float coatEnvF = pbrEnvBrdf(vec3(0.04), cr, nov).r * coat;
			float coatOcc = clamp(pow(nov + ao, exp2(-16.0 * cr - 1.0)) - 1.0 + ao, 0.0, 1.0);
			vec3 rc = normalize(mix(rMirror, n, cr * cr * 0.6));
			ambientDiffuse *= 1.0 - coatEnvF;
			// lookNight.z: the coat's mirror image of the sky is a bright veil on a side in shade (the paint there gets the dimmed ambient
			// light only): camouflage and markings disappear under it. Less of it keeps them legible.
#ifdef GFX_RT
			// traced (third pass): the coat shows what is really beside it (the sky's share of lookNight.z was a guard against a veil of
			// analytic sky on sides that in truth face a wall or the ground; a traced image needs no guard)
			vec3 coatEnv = mix(pbrEnvironment(rc, cr, l) * coatOcc * draw.lookNight.z, rtCoatRefl, rtCoatW);
			ambientSpecular = ambientSpecular * (1.0 - coatEnvF) + coatEnv * coatEnvF;
#else
			ambientSpecular = ambientSpecular * (1.0 - coatEnvF) + pbrEnvironment(rc, cr, l) * coatEnvF * coatOcc * draw.lookNight.z;
#endif
		}
	}
	vec3 ambient = ambientDiffuse + ambientSpecular;

	// emissive: full strength at night, held back by day so lit windows do not outshine sunlit walls (the level follows the time of day)
	vec3 emissive = emissiveMap * (draw.pbrSky.a * draw.pbrEnv.x);
	if (look)
	{
		// At night the lamps light the ground and walls themselves (gfx_vk_lamps.inl): the faint light the asset painted around them (below the
		// day threshold of the map) is turned down to lookNight.y of it, or a yard under floodlights is a flat cream pad.
		float nightAmt = clamp((draw.pbrEnv.x - 0.35) / 0.65, 0.0, 1.0);
		emissive *= mix(1.0, draw.lookNight.y, (1.0 - smoothstep(0.22, 0.32, glow)) * nightAmt);
		// soft limit (lookNight.x, before the exposure): lit skylights and window bands keep a gradation instead of going flat white
		float em = max(emissive.r, max(emissive.g, emissive.b));
		float ecap = draw.lookNight.x, eknee = 0.5 * ecap;
		if (ecap > 0.0 && em > eknee)
			emissive *= (eknee + (em - eknee) / (1.0 + (em - eknee) / (ecap - eknee))) / em;
	}

	vec3 lin = (direct * sunVis + fillLight + ambient + emissive) * draw.pbrSunCol.a;
#ifdef GFX_RT
	// The share of this pixel's light that the rays brought from last frame's picture: the traced mirror image and the part of the traced
	// bounce beyond the analytic sky / ground light. That light is already final (lamps, fire and the night relight are in the picture it was
	// read from), so the night relight and the lamps (gfx_post.frag PASS_RTEVENTLIGHTS) must not light it again: they read it from the
	// remake mark, 4 + share. Without this a mirror in a lamp pool was brightened by the lamps' factor (up to 80) and fed back through the
	// next frame's picture: fountains, glazed tile and the yards around them glared gold at night.
	float rtShare = 0.0;
	{
		const vec3 lw = vec3(0.2126, 0.7152, 0.0722);
		float tracedSpec = dot(ambientSpecular, lw) * max(rtBaseW, rtCoatW);
		float irrT = dot(irradiance, lw);
		float bounceExtra = traced && irrT > 1e-5 ? dot(ambientDiffuse, lw) * max(irrT - dot(irradianceAnalytic, lw), 0.0) / irrT : 0.0;
		float total = dot(direct * sunVis + fillLight + ambient + emissive, lw);
		rtShare = total > 1e-5 ? clamp((tracedSpec + bounceExtra) / total, 0.0, 0.99) : 0.0;
	}
#endif
	// See-through parts (glass, rotor discs; alpha blended): the alpha of the base colour is how much of the surface itself is there. What
	// the surface reflects is not thinned by it: a clean pane still mirrors the sky and the sun. The blend is "colour * alpha + behind *
	// (1 - alpha)", so the alpha written is the cover of surface plus reflection and the colour is divided by it.
	float alphaOut = clamp(base.a, 0.0, 1.0);
	if (draw.pbrEnv.w > 0.5)
	{
		float cover = alphaOut;
		float mirror = clamp(max(envF.r, max(envF.g, envF.b)), 0.0, 1.0);
		alphaOut = cover + (1.0 - cover) * mirror;
		vec3 through = (directDiffuse * sunVis + ambientDiffuse + emissive) * cover + directSpecular * sunVis + ambientSpecular;
		lin = through * draw.pbrSunCol.a / max(alphaOut, 1e-3);
		float peak = max(lin.r, max(lin.g, lin.b));
		if (peak > 1.0)
		{
			// a highlight brighter than the display: it covers what is behind it
			alphaOut = min(alphaOut * peak, 1.0);
			lin /= peak;
		}
	}
	vec3 disp = pbrEncode(lin) / comp;
	if (debug == 1) disp = pbrEncode(albedo);
	else if (debug == 2) disp = n * 0.5 + 0.5;
	else if (debug == 3) disp = vec3(rough);
	else if (debug == 4) disp = vec3(metal);
	else if (debug == 5) disp = vec3(aoMap);
	else if (debug == 6) disp = mix(pbrEncode(albedo) * 0.3, vec3(1.0, 0.0, 1.0), mask);
	else if (debug == 7) disp = pbrEncode(emissive);
	else if (debug == 8) disp = vec3(sunVis, aoScreen, comp);
	else if (debug == 11) disp = pbrEncode(direct * sunVis) / comp;
	else if (debug == 12) disp = pbrEncode(ambient) / comp;
	else if (debug == 13) disp = vec3(snow);
	if (any(isnan(disp))) disp = vec3(0.0);
	// the remake mark (opaque draws only, no blending): alpha 4 tells the screen space sun shadow that this pixel shadows itself
#ifdef GFX_RT
	outColor = vec4(min(disp, vec3(3.0)), draw.pbrComp.w > 0.5 ? 4.0 + rtShare : alphaOut);
#else
	outColor = vec4(min(disp, vec3(3.0)), draw.pbrComp.w > 0.5 ? 4.0 : alphaOut);
#endif
}

// Motion image of the temporal anti-aliasing (gfx_vk_motion.inl): pbrPrevVP takes this frame's world position of a moving object to the
// clip space of the previous frame. Written: the way from this pixel to where the point was then (in texture coordinates of the screen),
// the distance from the camera, and 1 for "something moving is here".
void motionMain()
{
	vec4 pc = draw.pbrPrevVP * vec4(vWorldPos.xyz, 1.0);
	vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
	vec2 prevUv = q * draw.pbrPrevRect.zw + draw.pbrPrevRect.xy;
	vec2 curUv = gl_FragCoord.xy / draw.viewport.zw;
	outColor = vec4(prevUv - curUv, 1.0 / gl_FragCoord.w, pc.w > 0.0 ? 1.0 : 0.0);
}

void main()
{
	if (draw.constructClip.x > 0.5)
	{
		if (vWorldPos.z > draw.constructClip.y || vWorldPos.z < draw.constructClip.z)
			discard;
	}
	if (draw.pbr.x > 1.5)
	{
		motionMain();
		return;
	}
	if (draw.pbr.x > 0.5)
	{
		pbrMain();
		return;
	}
	if (draw.relief.x > 0.0)
	{
		scorchRelief();
		return;
	}
	vec4 current = vDiffuse;
	vec4 diffuse = vDiffuse;
	vec3 highlight = vec3(0.0);
	const bool pixelLit = vWorldPos.w > 0.5;
	if (pixelLit)
	{
		diffuse = litPixel(vWorldPos.xyz, vWorldNormal, highlight);
		current = diffuse;
	}

	for (uint i = 0u; i < 4u; ++i)
	{
		uvec4 s0 = draw.stage[2u * i];
		uvec4 s1 = draw.stage[2u * i + 1u];
		uint colorOp = s0.x;
		if (colorOp == 1u)
			break;                                    // stage disabled: this and all later stages are skipped

		vec4 tex = vec4(1.0);
		if (s1.w != 0u)
			tex = sampleStage(i, draw.pointParams.w > 0.5 ? vec4(gl_PointCoord, 0.0, 1.0) : vUv[i]);

		vec4 c1 = argument(s0.y, current, tex, diffuse);
		vec4 c2 = argument(s0.z, current, tex, diffuse);
		vec4 c0 = argument(s1.z, current, tex, diffuse);
		vec4 color = operate(colorOp, c0, c1, c2, current, tex, diffuse);

		float alpha = current.a;
		uint alphaOp = s0.w;
		if (alphaOp != 1u)
		{
			vec4 a1 = argument(s1.x, current, tex, diffuse);
			vec4 a2 = argument(s1.y, current, tex, diffuse);
			alpha = operate(alphaOp, a1, a1, a2, current, tex, diffuse).a;
		}
		current = vec4(color.rgb, alpha);
	}

	if (draw.pbrEnv.z > 0.5)
		current.a = alphaCoverage(current.a);
	else if (draw.flags.w != 0u)
	{
		float a = current.a;
		float ref = draw.alphaRef.x;
		uint f = draw.flags.z;
		bool pass = true;
		if (f == 1u) pass = false;
		else if (f == 2u) pass = a < ref;
		else if (f == 3u) pass = a == ref;
		else if (f == 4u) pass = a <= ref;
		else if (f == 5u) pass = a > ref;
		else if (f == 6u) pass = a != ref;
		else if (f == 7u) pass = a >= ref;
		if (!pass) discard;
	}

	if (draw.softA.w > 0.5)
	{
		// particles fade out where they meet the geometry behind them
		float sceneDepth = texture(depthCopy, gl_FragCoord.xy / draw.softB.xy).r;
		float sceneZ = draw.softA.y / (sceneDepth + draw.softA.x);		// the game's projection is right handed: depth = -[2][2] + [3][2] / distance
		float fragZ = draw.softA.y / (gl_FragCoord.z + draw.softA.x);
		float f = clamp((sceneZ - fragZ) / draw.softA.z, 0.0, 1.0);
		f = f * f * (3.0 - 2.0 * f);
		if (sceneDepth >= 0.99999) f = 1.0;
		if (draw.softA.w > 1.5) current.rgb *= f; else current.a *= f;
	}

	if (pixelLit)
	{
		// the highlight is scaled by the surface colour so dark materials and shadowed areas do not glow; it may exceed 1 (HDR scene, feeds the bloom)
		float lum = dot(current.rgb, vec3(0.299, 0.587, 0.114));
		current.rgb += highlight * (0.25 + 0.75 * clamp(lum * 1.6, 0.0, 1.0)) * current.a;
		outColor = vec4(clamp(current.rgb, 0.0, 2.5), clamp(current.a, 0.0, 1.0));
		return;
	}
	outColor = clamp(current, 0.0, 1.0);
}
