#version 450
// The passes over VRAM's image and the picture (glr.c), at SCALE times VRAM's size. KIND picks the pass:
// 0 writes the CPU's words into VRAM (words is VRAM-sized, in VRAM's colors)
// 1 copies within VRAM, reading from the sample copy
// 2 makes the 15-bit picture, 3 the 24-bit one, 4 the 24-bit one with its chroma smoothed
// 5 downsamples the picture at scale by averaging
// 6 draws a replacement texture (vram here, filtered) over words the CPU wrote
// 7 reads VRAM at 1x from the middle of each pixel, for reading it back
// rect holds the pass's origin at scale (x, y) and the source's origin in VRAM pixels (for 6, the size at
// scale instead). mask sets the mask bit, for copies and uploads that set it.
layout(constant_id = 0) const int SCALE = 1;
layout(constant_id = 1) const int KIND = 0;
// VRAM's lines: 512, or 1024 on the arcade boards with 2 MB of it
layout(constant_id = 2) const int LINES = 512;

layout(set = 0, binding = 0) uniform highp sampler2D vram;
layout(set = 0, binding = 1) uniform highp sampler2D words;

layout(push_constant) uniform Constants {
	ivec4 rect;
	int mask;
} k;

layout(location = 0) out vec4 color;

int word(int x, int y) {
	vec4 c = texelFetch(vram, ivec2((x & 1023) * SCALE + SCALE / 2, (y & (LINES - 1)) * SCALE + SCALE / 2), 0);
	ivec4 q = ivec4(round(c * 255.0)) >> 3;
	return q.r | q.g << 5 | q.b << 10 | (q.a >> 4) << 15;
}

// Pixel r of a 24-bit picture
vec3 rgb24(ivec2 r) {
	int byte = k.rect.z * 2 + r.x * 3, y = k.rect.w + r.y;
	int v = (word(byte >> 1, y) | word((byte >> 1) + 1, y) << 16) >> ((byte & 1) * 8);
	return vec3(ivec3(v, v >> 8, v >> 16) & 255) / 255.0;
}

void main() {
	ivec2 d = ivec2(gl_FragCoord.xy), origin = k.rect.xy, src = k.rect.zw;
	ivec2 size = ivec2(1024, LINES) * SCALE;
	if (KIND == 0) {
		vec4 w = texelFetch(words, d / SCALE, 0);
		color = vec4(w.rgb, max(w.a, float(k.mask)));
	} else if (KIND == 1) {
		vec4 c = texelFetch(vram, (src * SCALE + d - origin) % size, 0);
		color = vec4(c.rgb, max(c.a, float(k.mask)));
	} else if (KIND == 2) {
		color = vec4(texelFetch(vram, (src * SCALE + d - origin) % size, 0).rgb, 1.0);
	} else if (KIND == 6) {
		// A replacement over a rectangle rect.zw in size at scale. It takes the replacement's colour and the
		// semi-transparency bit of the game's own word there (words), and gives nothing where it's clear.
		vec4 c = texture(vram, (vec2(d - origin) + 0.5) / vec2(k.rect.zw));
		vec4 w = texelFetch(words, d / SCALE, 0);
		// Cut each colour to 5 bits, as VRAM keeps them
		vec3 rgb = floor(c.rgb * 255.0 / 8.0) * 8.0 / 255.0;
		// Black with the bit clear would mean no texel at all, so use the darkest red instead
		if (w.a < 0.5 && all(lessThan(rgb, vec3(8.0 / 255.0)))) rgb.r = 8.0 / 255.0;
		color = c.a < 0.5 ? vec4(0.0) : vec4(rgb, w.a);
	} else if (KIND == 5) {
		// Downsampling: average the SCALE by SCALE pixels the scaled picture has for this pixel
		vec4 sum = vec4(0.0);
		for (int j = 0; j < SCALE; j++)
			for (int i = 0; i < SCALE; i++) sum += texelFetch(vram, d * SCALE + ivec2(i, j), 0);
		color = vec4(sum.rgb / float(SCALE * SCALE), 1.0);
	} else if (KIND == 3) {
		color = vec4(rgb24((d - origin) / SCALE), 1.0);
	} else if (KIND == 7) {
		color = texelFetch(vram, d * SCALE + SCALE / 2, 0);
	} else {
		// Chroma smoothing: keep the pixel's brightness, but blend its color with its neighbours' (BT.601)
		ivec2 r = (d - origin) / SCALE;
		const vec3 luma = vec3(0.299, 0.587, 0.114);
		vec3 c = rgb24(r);
		vec3 sum = c * 4.0 + rgb24(r + ivec2(-1, 0)) + rgb24(r + ivec2(1, 0)) + rgb24(r + ivec2(0, -1)) + rgb24(r + ivec2(0, 1));
		vec3 avg = sum / 8.0;
		color = vec4(clamp(avg + dot(c - avg, luma), 0.0, 1.0), 1.0);
	}
}
