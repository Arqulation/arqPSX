#version 450
// Draws the GPU's primitives into VRAM's image, which is SCALE times VRAM's size (glr.c). Each vertex is
// put in place, and whatever the fragments need from its primitive is passed on unchanged.
layout(constant_id = 0) const int SCALE = 1;
// VRAM's lines: 512, or 1024 on the arcade boards with 2 MB of it
layout(constant_id = 3) const int LINES = 512;

// x | y << 16 (signed, in 1/16 VRAM pixels), page | CLUT << 16, the window's u | v << 16, and the flags
layout(location = 0) in uvec4 a_head;
// The planes for u, v, red, green and blue: their bases, then x steps, then y steps
layout(location = 1) in uvec4 a_plane0;
layout(location = 2) in uvec4 a_plane1;
layout(location = 3) in uvec4 a_plane2;
layout(location = 4) in uvec4 a_plane3;
// For PGXP: the texture coordinates' bounds, u, v and w at the vertex, and the vertex color
layout(location = 5) in vec4 a_bounds;
layout(location = 6) in vec3 a_uvw;
layout(location = 7) in vec3 a_rgb;

layout(location = 0) flat out uvec4 v_info;
layout(location = 1) flat out uvec4 v_plane0;
layout(location = 2) flat out uvec4 v_plane1;
layout(location = 3) flat out uvec4 v_plane2;
layout(location = 4) flat out uvec4 v_plane3;
layout(location = 5) flat out uint v_flags;
layout(location = 6) out vec2 v_uv;
layout(location = 7) out vec3 v_rgb;
layout(location = 8) flat out vec4 v_bounds;

void main() {
	ivec2 at = ivec2(int(a_head.x << 16) >> 16, int(a_head.x) >> 16);
	uint flags = a_head.w;
	// Flag 8192 marks the part of a primitive below VRAM's last line. It's drawn LINES up, at VRAM's top.
	if ((flags & 8192u) != 0u) at.y -= LINES * 16;
	float zoom = float(SCALE);
	// Pixels are sampled at their top-left corners, as the GPU does
	vec2 p = (vec2(at) / 16.0 * zoom + 0.5) / (vec2(1024.0, float(LINES)) * zoom) * 2.0 - 1.0;
	// PGXP's w gives perspective-correct texture coordinates and the depth for the depth buffer. Anything
	// else gets the farthest depth.
	float w = (flags & 2048u) != 0u ? a_uvw.z : 1.0;
	float z = (flags & 4096u) != 0u ? clamp(a_uvw.z / 65536.0, 0.0, 1.0) : 1.0;
	gl_Position = vec4(p * w, z * w, w);
	v_uv = a_uvw.xy;
	v_rgb = a_rgb;
	v_bounds = a_bounds;
	v_info = uvec4(a_head.y & 0xFFFFu, a_head.y >> 16, a_head.z & 0xFFFFu, a_head.z >> 16);
	v_flags = flags;
	v_plane0 = a_plane0;
	v_plane1 = a_plane1;
	v_plane2 = a_plane2;
	v_plane3 = a_plane3;
}
