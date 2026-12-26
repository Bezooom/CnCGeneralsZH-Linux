#version 450
// Native Vulkan backend: terrain drawn from physically based materials (gfx_vk_terrain.inl, docs/TERRAIN_MATERIALS.md).
// The vertices are the height map cells of the engine (position, baked vertex light, two texture coordinate sets of the tile atlas);
// only the position is used here. Everything else comes from the world position in the fragment stage.

layout(location = 0) in vec3 inPos;

layout(std140, set = 0, binding = 0) uniform Terrain
{
	mat4 wvp;              // D3D row-major matrix, read as is: GLSL's M * v equals D3D's v * M
	mat4 world;
	mat4 prevVP;           // world space to the clip space of the previous frame
	vec4 viewport;         // x, y, width, height of the render pass in pixels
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
	vec4 look;             // Look D2: x snow de-lilac, y ground micro-detail calm, zw sceneJitter (clip space)
} T;

layout(location = 0) out vec3 vWorld;

void main()
{
	vWorld = (T.world * vec4(inPos, 1.0)).xyz;
	// the same expressions as gfx_fixed.vert: the later passes over the same vertices (cloud and light map, shroud) must land on the same depth
	vec4 p = T.wvp * vec4(inPos.xyz, 1.0);
	p.y = -p.y;
	p.xy += vec2(1.0 / T.viewport.z, 1.0 / T.viewport.w) * p.w;
	p.xy += T.look.zw * p.w;
	gl_Position = p;
}
