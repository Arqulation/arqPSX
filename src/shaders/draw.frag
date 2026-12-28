#version 450
// Draws a primitive's pixels the way the GPU does (glr.c), at SCALE times VRAM's size. Texels are read
// from the sample copy of VRAM through the page, CLUT and window, and shading and dithering follow the
// GPU's stepping of its planes. OPTIONS are the glr.h GLR_* flags that change how it draws: 1 bilinear
// filtering, 2 the dither pattern at the scaled-up pixels, 4 no dithering, 8 true color, 64 JINC2,
// 128 xBR, 2048 16-bit textures read at scale.
layout(constant_id = 0) const int SCALE = 1;
layout(constant_id = 1) const int OPTIONS = 0;
// KIND is the kind of primitive the pipeline draws (glr.c's), so each pipeline does only its own work:
// 1 textured, 2 raw (texels used as they are), the texture's depth (1 4-bit, 2 8-bit, 3 15-bit) << 2,
// 16 PGXP (interpolated), 32 a line at 1x (stepped as the GPU does)
layout(constant_id = 2) const int KIND = 0;
// VRAM's lines: 512, or 1024 on the arcade boards with 2 MB of it
layout(constant_id = 3) const int LINES = 512;

layout(set = 0, binding = 0) uniform highp sampler2D vram;
#ifdef FETCH
// Built with FETCH (fetch_draw.frag.h), the shader reads VRAM's image under the pixel as earlier
// primitives left it (framebuffer fetch), for blending here (glr.c's F_FETCH) and the mask test (F_CHECK)
layout(input_attachment_index = 0, set = 0, binding = 1) uniform subpassInput target;
#endif

layout(location = 0) flat in uvec4 v_info;
layout(location = 1) flat in uvec4 v_plane0;
layout(location = 2) flat in uvec4 v_plane1;
layout(location = 3) flat in uvec4 v_plane2;
layout(location = 4) flat in uvec4 v_plane3;
layout(location = 5) flat in uint v_flags;
layout(location = 6) in vec2 v_uv;
layout(location = 7) in vec3 v_rgb;
layout(location = 8) flat in vec4 v_bounds;

layout(location = 0) out vec4 color;

// The GPU's dither value at a pixel: -4, 0, -3, 1 / 2, -2, 3, -1 / -3, 1, -4, 0 / 3, -1, 2, -2. Lines 2
// and 3 are lines 0 and 1 rotated by two places, so it's worked out from lines 0 and 1 packed at 3 bits a
// value. That avoids indexing a table, which was noticeably slow on Turnip.
int ditherAt(ivec2 q) {
	return ((8219232 >> ((q.y & 1) * 12 + (((q.x & 3) + (q.y & 2)) & 3) * 3)) & 7) - 4;
}

// Turns a VRAM pixel's colour back into its word. Each channel is its byte divided by 8 and rounded
// down, computed as (byte / 255) * 255 / 8 plus a sixteenth so it doesn't have to round to bytes first.
// The mask bit comes from alpha.
int wordOf(vec4 c) {
	ivec3 q = ivec3(c.rgb * 31.875 + 0.0625);
	return q.r | q.g << 5 | q.b << 10 | (c.a > 0.5 ? 0x8000 : 0);
}

int word(int x, int y) {
	return wordOf(texelFetch(vram, ivec2((x & 1023) * SCALE + SCALE / 2, (y & (LINES - 1)) * SCALE + SCALE / 2), 0));
}

// With option 2048 (high textures), reads a 16-bit texel's word at the scaled-up pixel sub16 inside it
ivec2 sub16;
int word16(int x, int y) {
	if ((OPTIONS & 2048) == 0) return word(x, y);
	return wordOf(texelFetch(vram, ivec2((x & 1023) * SCALE + sub16.x, (y & (LINES - 1)) * SCALE + sub16.y), 0));
}

// A plane's value at VRAM pixel p and, scaled up, at sub-pixel sub of it: the sub-pixels are centred on
// the value the GPU works out for the pixel (from (sub - (SCALE - 1) / 2) / SCALE of a pixel before it
// to as far past), so none of a primitive's edge pixels reaches past what the GPU draws there (a
// tile's last column reading its neighbour's first texel shows as a seam)
uint plane(uint base, uint dx, uint dy, ivec2 p, ivec2 sub) {
	ivec2 k = 2 * sub - (SCALE - 1);
	return base + dx * uint(p.x) + dy * uint(p.y) + uint(int(dx) / (2 * SCALE) * k.x + int(dy) / (2 * SCALE) * k.y);
}
int at(uint base, uint dx, uint dy, ivec2 p, ivec2 sub) {
	return int(plane(base, dx, dy, p, sub) >> 24);
}
// The same with its fraction, for filtering
float atf(uint base, uint dx, uint dy, ivec2 p, ivec2 sub) {
	return float(plane(base, dx, dy, p, sub) >> 8) / 65536.0;
}

// The texel at uv. The texture window is applied first, then the page is read (through the CLUT for
// 4- and 8-bit).
int texel(ivec2 uv) {
	int wu = int(v_info.z), wv = int(v_info.w);
	uv &= 255;
	uv.x = (uv.x & ~((wu & 31) << 3)) | (((wu >> 5) & wu & 31) << 3);
	uv.y = (uv.y & ~((wv & 31) << 3)) | (((wv >> 5) & wv & 31) << 3);
	int page = int(v_info.x), clut = int(v_info.y);
	int px = (page & 15) * 64, py = ((page >> 4) & 3) * 256, mode = ((KIND >> 2) & 3) - 1;
	int cx = (clut & 63) * 16, cy = (clut >> 6) & (LINES - 1);
	if ((page & 256) != 0 && mode < 2) {
		// The earlier chip's small blocks (gpu.c's blockTexel)
		int x = mode == 0 ? (uv.x >> 2 & 3) | (uv.y & 15) << 2 : (uv.x >> 1 & 7) | (uv.y & 7) << 3 | (uv.x >> 4 & 1) << 6;
		int y = mode == 0 ? (uv.y & 0xF0) | (uv.x >> 4 & 15) : (uv.y & 0xF8) | (uv.x >> 5 & 7);
		int w = word(px + x, py + y);
		return mode == 0 ? word(cx + ((w >> ((uv.x & 3) * 4)) & 15), cy) : word(cx + ((w >> ((uv.x & 1) * 8)) & 255), cy);
	}
	if (mode == 0) {
		int w = word(px + (uv.x >> 2), py + uv.y);
		return word(cx + ((w >> ((uv.x & 3) * 4)) & 15), cy);
	}
	if (mode == 1) {
		int w = word(px + (uv.x >> 1), py + uv.y);
		return word(cx + ((w >> ((uv.x & 1) * 8)) & 255), cy);
	}
	return word16(px + uv.x, py + uv.y);
}

// A texel's colour (5-bit values), with alpha saying whether it's drawn at all (a texel of 0 isn't)
vec4 texc(ivec2 uv) {
	int s = texel(clamp(uv, ivec2(v_bounds.xy), ivec2(v_bounds.zw)));
	return vec4(vec3(ivec3(s, s >> 5, s >> 10) & 31), s != 0 ? 1.0 : 0.0);
}

// The filters fetch their texels in one loop so the compiler makes only one copy of texel(). Bilinear
// reads the 2x2 around the point and JINC2 the 4x4, weighting each texel as it comes and leaving out
// transparent ones. xBR keeps its twelve texels for its edge tests.
const ivec2 xbrAt[12] = ivec2[12](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1), ivec2(0, -1), ivec2(-1, 0), ivec2(1, -1),
                                  ivec2(-1, 1), ivec2(2, 0), ivec2(2, 1), ivec2(0, 2), ivec2(1, 2));

// xBR's colour difference, weighted mostly by luma
float diff(vec4 a, vec4 b) {
	const mat3 yuv = mat3(0.299, -0.169, 0.5, 0.587, -0.331, -0.419, 0.114, 0.5, -0.081);
	vec3 d = abs(yuv * (a.rgb - b.rgb));
	return dot(d, vec3(48.0, 7.0, 6.0)) + (a.a != b.a ? 1000.0 : 0.0);
}

vec3 filtered(vec2 uvf, vec3 nearest) {
	// Not const, because glslang makes broken SPIR-V for a const derived from specialization constants
	bool jinc = (OPTIONS & 64) != 0, xbr = !jinc && (OPTIONS & 128) != 0;
	const float wa = 0.44 * 3.14159265, wb = 0.82 * 3.14159265;
	vec2 g = uvf - 0.5, fr = fract(g), fp = fract(uvf);
	ivec2 b = ivec2(floor(g)), e = ivec2(floor(uvf)), dir = ivec2(fp.x < 0.5 ? -1 : 1, fp.y < 0.5 ? -1 : 1);
	int size = jinc ? 4 : 2, n = xbr ? 12 : size * size, back = jinc ? 1 : 0;
	vec4 sum = vec4(0.0), t[12];
	vec3 lo = vec3(31.0), hi = vec3(0.0);
	for (int k = 0; k < n; k++) {
		ivec2 o = ivec2(k % size, k / size) - back;
		vec4 s = texc(xbr ? e + xbrAt[k] * dir : b + o);
		if (xbr) {
			t[k] = s;
			continue;
		}
		if (s.a == 0.0) continue;
		float w;
		// JINC2 weights by a windowed jinc of the distance (sin(a x) sin(b x) / x^2) and tracks the colour
		// range of the nearest four
		if (jinc) {
			float x = distance(vec2(o), fr);
			w = x < 1e-4 ? wa * wb : sin(x * wa) * sin(x * wb) / (x * x);
			if (o.x >= 0 && o.x <= 1 && o.y >= 0 && o.y <= 1) {
				lo = min(lo, s.rgb);
				hi = max(hi, s.rgb);
			}
		} else {
			w = (o.x == 1 ? fr.x : 1.0 - fr.x) * (o.y == 1 ? fr.y : 1.0 - fr.y);
		}
		sum += vec4(s.rgb, 1.0) * w;
	}
	if (!jinc && !xbr) return sum.rgb / sum.w;
	// Pull JINC2's result halfway into the nearest four's range, which cuts down ringing
	if (jinc) {
		if (sum.w <= 0.0 || hi.r < lo.r) return nearest;
		vec3 c = sum.rgb / sum.w;
		return clamp(mix(c, clamp(c, lo, hi), 0.5), 0.0, 31.0);
	}
	// xBR (level 1): if there's an edge at the corner this point lies toward, the quarter of the texel
	// nearest that corner takes the colour of the neighbour across the edge. Whether there's an edge is
	// judged from the colour differences around it.
	vec4 E = t[0], F = t[1], H = t[2], I = t[3], B = t[4], D = t[5], C = t[6], G = t[7], F4 = t[8], I4 = t[9], H5 = t[10], I5 = t[11];
	vec2 q = vec2(dir.x > 0 ? fp.x : 1.0 - fp.x, dir.y > 0 ? fp.y : 1.0 - fp.y);
	float across = diff(E, C) + diff(E, G) + diff(I, F4) + diff(I, H5) + 4.0 * diff(H, F);
	float along = diff(H, D) + diff(H, I5) + diff(F, I4) + diff(F, B) + 4.0 * diff(E, I);
	if (!(across < along) || diff(E, F) == 0.0 || diff(E, H) == 0.0) return nearest;
	vec4 px = diff(E, F) <= diff(E, H) ? F : H;
	if (px.a == 0.0) return nearest;
	float a = clamp((q.x + q.y - 1.5) / 0.1 + 0.5, 0.0, 1.0);
	return mix(nearest, px.rgb, a);
}

// For a line at 1x (32768): whether the GPU steps onto VRAM pixel q (glrLine). A line doesn't use planes
// u and v, so they describe the line instead: its start (x | y << 16), its step count, its major axis and
// direction, and its minor axis's start and step (whole pixels plus a 32-bit fraction).
bool onLine(ivec2 q) {
	ivec2 o = ivec2(int(v_plane0.x << 16) >> 16, int(v_plane0.x) >> 16);
	uint info = v_plane1.y;
	bool tall = (info & 2048u) != 0u;
	int i = tall ? ((info & 4096u) != 0u ? o.y - q.y : q.y - o.y) : q.x - o.x;
	if (i < 0 || i > int(info & 2047u)) return false;
	// The minor axis at step i is its start, plus i whole steps, plus the top 32 bits of
	// start + i * fraction. That's built from 16-bit halves so it doesn't need 64-bit integers.
	uint fraction = v_plane2.z, a = uint(i) * (fraction & 0xFFFFu), b = uint(i) * (fraction >> 16);
	uint lo = b << 16, hi = b >> 16;
	uint sum = lo + a;
	hi += sum < lo ? 1u : 0u;
	uint total = sum + v_plane0.y;
	hi += total < sum ? 1u : 0u;
	int m = (tall ? o.x : o.y) + i * (int((info >> 13) & 3u) - 1) + int(hi);
	return m == (tall ? q.x : q.y);
}

void main() {
	ivec2 f = ivec2(gl_FragCoord.xy), p = f / SCALE, sub = f - p * SCALE;
	int flags = int(v_flags);
	// A part drawn LINES up (8192, below VRAM's last line) takes its planes from where it really is, LINES
	// down. Dithering and skipped lines come out the same either way, since LINES is a multiple of 4.
	ivec2 here = p + ivec2(0, (flags & 8192) != 0 ? LINES : 0);
	// 65536 and 131072: drawn 2048 pixels right of or below where it really is (the GPU's 11-bit
	// coordinates)
	here -= ivec2((flags & 65536) != 0 ? 2048 : 0, (flags & 131072) != 0 ? 2048 : 0);
	if ((KIND & 32) != 0 && !onLine(here)) discard;
	if ((flags & 128) != 0 && (p.y & 1) == ((flags >> 8) & 1)) discard;
	ivec2 dp = (OPTIONS & 2) != 0 ? f : p;
	int d = (flags & 4) != 0 && (OPTIONS & 4) == 0 ? ditherAt(dp) : 0;
	// A raw textured primitive's colour isn't used
	ivec3 c = ivec3(0);
	if ((KIND & 3) != 3) {
		c = (KIND & 16) != 0 ? ivec3(clamp(v_rgb, 0.0, 255.0))
		                        : ivec3(at(v_plane0.z, v_plane1.w, v_plane3.x, here, sub), at(v_plane0.w, v_plane2.x, v_plane3.y, here, sub),
		                                at(v_plane1.x, v_plane2.y, v_plane3.z, here, sub));
	}
	int mask = (flags >> 3) & 1;
	bool trueColor = (OPTIONS & 8) != 0;
	// o8 is the result as the target keeps it, 5-bit values times 8. blended says whether it's
	// semi-transparent: every pixel of an untextured primitive, or a textured one's texels with their top
	// bit set.
	vec3 o8;
	bool blended = true;
	if ((KIND & 1) != 0) {
		vec2 uvf = (KIND & 16) != 0 ? clamp(v_uv, v_bounds.xy, v_bounds.zw)
		                               : vec2(atf(v_plane0.x, v_plane1.y, v_plane2.z, here, sub), atf(v_plane0.y, v_plane1.z, v_plane2.w, here, sub));
		// Upscaled, a pixel's sub-pixels at a primitive's far edge reach past the texels the console reads
		// at that pixel's centre: kept within the primitive's texture coordinates, as PGXP's are, so no
		// texel from beyond its edge shows as a seam
		if (SCALE > 1 && (KIND & 16) == 0) uvf = clamp(uvf, v_bounds.xy, v_bounds.zw + 0.999);
		sub16 = ivec2(fract(uvf) * float(SCALE));
		ivec2 uv = ivec2(floor(uvf));
		// 16384: an unflipped rectangle starting at an odd U reads each texel that starts a cache block
		// (16, 8 or 4 texels, by depth) from the texel before it
		int block = ((KIND >> 2) & 3) == 1 ? 15 : ((KIND >> 2) & 3) == 2 ? 7 : 3;
		if ((flags & 16384) != 0 && (uv.x & block) == 0) uv.x -= 1;
		int t = texel(uv);
		sub16 = ivec2(SCALE / 2);
		bool semi = (t & 0x8000) != 0;
		blended = semi;
		if (t == 0) discard;
		if (((flags & 16) != 0 && semi) || ((flags & 32) != 0 && !semi)) discard;
		vec3 tc = vec3(ivec3(t, t >> 5, t >> 10) & 31);
		// Options: 1 bilinear, 64 JINC2, 128 xBR
		if ((OPTIONS & 193) != 0) tc = filtered(uvf, tc);
		if ((KIND & 2) != 0) o8 = tc * 8.0;
		else if (trueColor) o8 = clamp(tc * vec3(c) / 16.0, 0.0, 255.0);
		else o8 = vec3(clamp((((ivec3(round(tc)) * c) >> 4) + d) >> 3, 0, 31)) * 8.0;
		mask |= t >> 15;
	} else {
		o8 = trueColor ? vec3(c) : vec3(clamp((c + d) >> 3, 0, 31)) * 8.0;
	}
#ifdef FETCH
	// 2097152 (F_CHECK) is the mask test: nothing is drawn over a pixel with the mask bit set. 262144
	// (F_FETCH) blends semi-transparency here in mode (flags >> 19) & 3, using the same sums as the blend
	// unit (glr.c's blendState) on the bytes VRAM's image keeps. The modes average with what's under it
	// (plus 2, as the blend constant leaves it), add, subtract, and add a quarter.
	vec4 under = subpassLoad(target);
	if ((flags & 2097152) != 0 && under.a > 0.5) discard;
	if ((flags & 262144) != 0 && blended) {
		vec3 b = under.rgb * 255.0;
		int mode = (flags >> 19) & 3;
		vec3 v = mode == 0 ? (o8 + 2.0 + b) * 0.5 : mode == 1 ? b + o8 + 0.25 : mode == 2 ? b - o8 - 0.25 : b + o8 / 4.0 + 0.25;
		color = vec4(clamp(v, 0.0, 255.0) / 255.0, float(mask));
		return;
	}
#endif
	vec3 value = (flags & 512) != 0 ? o8 / 4.0 + 0.25 : o8 + ((flags & 64) != 0 ? 2.0 : 0.25);
	color = vec4(value / 255.0, float(mask));
}
