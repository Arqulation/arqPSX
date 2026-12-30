/* A real EGL shared-context unload regression (Linux; no game or retail BIOS).
 * Build: cmake --build build --target hardware-unload-test
 * Run: EGL_PLATFORM=surfaceless build/hardware-unload-test
 * Exit 77 means no usable EGL shared context is available.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "libretro.h"
#include "gles.h"

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s\n", message); exit(1); } } while (0)

static const struct retro_core_option_v2_definition* definitions;
static struct retro_hw_render_callback hw;
static struct Gles* frontend;
static char folder[] = "/tmp/arq_psx-hardware-unload-XXXXXX";
static bool threaded;
static void* display;
static void* context;
static unsigned (*makeCurrent)(void*, void*, void*, void*);
static unsigned (*destroyContext)(void*, void*);

// A frontend uses an EGLConfig. The standalone helper may use EGL_NO_CONFIG_KHR,
// which cannot exercise glesCreateShared's frontend-config path on every driver.
static bool frontendContext(void) {
	void* (*currentDisplay)(void);
	unsigned (*chooseConfig)(void*, const int32_t*, void**, int32_t, int32_t*);
	void* (*createContext)(void*, void*, void*, const int32_t*);
#define EGL_FN(fn, name) (*(void**) &(fn) = glesProc(frontend, name))
	EGL_FN(currentDisplay, "eglGetCurrentDisplay");
	EGL_FN(chooseConfig, "eglChooseConfig");
	EGL_FN(createContext, "eglCreateContext");
	EGL_FN(makeCurrent, "eglMakeCurrent");
	EGL_FN(destroyContext, "eglDestroyContext");
#undef EGL_FN
	if (!currentDisplay || !chooseConfig || !createContext || !makeCurrent || !destroyContext) return false;
	display = currentDisplay();
	const int32_t attributes[] = { 0x3040, 0x0040, 0x3033, 0x0001, 0x3038 };
	const int32_t version[] = { 0x3098, 3, 0x3038 };
	void* config = NULL;
	int32_t count = 0;
	if (!chooseConfig(display, attributes, &config, 1, &count) || !count) return false;
	context = createContext(display, config, NULL, version);
	return context && makeCurrent(display, NULL, NULL, context);
}

static void logging(enum retro_log_level level, const char* fmt, ...) {
	char line[4096];
	va_list args;
	va_start(args, fmt);
	vsnprintf(line, sizeof line, fmt, args);
	va_end(args);
	if (strstr(line, "OpenGL")) fputs(line, stderr);
	if (strstr(line, "on a thread of its own")) threaded = true;
}

static retro_proc_address_t proc(const char* name) {
	return (retro_proc_address_t) glesProc(frontend, name);
}

static uintptr_t framebuffer(void) { return 0; }

static bool environment(unsigned command, void* data) {
	switch (command) {
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned*) data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		definitions = ((const struct retro_core_options_v2*) data)->definitions;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback*) data)->log = logging;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char**) data = folder;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		if (!strcmp(v->key, "arq_psx_renderer")) v->value = "OpenGL";
		else if (!strcmp(v->key, "arq_psx_card1")) v->value = "Off";
		else for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; d++) {
			if (!strcmp(v->key, d->key)) { v->value = d->default_value; break; }
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool*) data = false;
		return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
		*(int*) data = 3;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool*) data = false;
		return true;
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		struct retro_hw_render_callback* callback = data;
		callback->get_proc_address = proc;
		callback->get_current_framebuffer = framebuffer;
		hw = *callback;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		return true;
	default:
		return false;
	}
}

static void video(const void* data, unsigned width, unsigned height, size_t pitch) {}
static size_t audio(const int16_t* data, size_t frames) { return frames; }
static void poll(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }

// Not Mesa's own, "name:queue": it starts its shader compilers as it needs them, in any cycle, and keeps them.
static unsigned threads(void) {
	DIR* dir = opendir("/proc/self/task");
	CHECK(dir, "open the process's thread list");
	unsigned count = 0;
	struct dirent* entry;
	while ((entry = readdir(dir))) {
		if (entry->d_name[0] == '.') continue;
		char path[300], name[32] = "";
		snprintf(path, sizeof path, "/proc/self/task/%s/comm", entry->d_name);
		FILE* file = fopen(path, "r");
		if (!file) continue;  // (it has just ended)
		if (!fgets(name, sizeof name, file)) name[0] = 0;
		fclose(file);
		if (!strchr(name, ':')) count++;
	}
	closedir(dir);
	return count;
}

// Linux lists a joined thread for up to a millisecond more, so a count over the most allowed is taken
// again for up to two seconds; a thread left running is still there then.
static unsigned threadsLeft(unsigned most) {
	unsigned count = threads();
	for (int i = 0; count > most && i < 2000; i++) {
		usleep(1000);
		count = threads();
	}
	return count;
}

static void asset(const char* name, const void* data, size_t size) {
	char path[4096];
	snprintf(path, sizeof path, "%s/%s", folder, name);
	FILE* file = fopen(path, "wb");
	CHECK(file, "create generated test asset");
	CHECK(fwrite(data, 1, size, file) == size, "write generated test asset");
	CHECK(!fclose(file), "close generated test asset");
}

int main(void) {
	setenv("PSX_JIT", "0", 1);
	setenv("PSX_GPU_THREAD", "0", 1);
	char error[256] = "";
	frontend = glesCreateContext(error, sizeof error);
	if (!frontend) { fprintf(stderr, "SKIP: %s\n", error); return 77; }
	if (!frontendContext()) { fprintf(stderr, "SKIP: no configured EGL frontend context\n"); glesDestroy(frontend); return 77; }
	CHECK(mkdtemp(folder), "create temporary asset folder");
	uint32_t* bios = calloc(1, 512 * 1024);
	CHECK(bios, "allocate generated test BIOS");
	bios[0] = 0x0bf00000;  // j 0xbfc00000; nop: no game code needed
	asset("scph5501.bin", bios, 512 * 1024);
	free(bios);
	uint8_t exe[2048] = "PS-X EXE";
	asset("test.exe", exe, sizeof exe);
	retro_set_environment(environment);
	retro_set_video_refresh(video);
	retro_set_audio_sample_batch(audio);
	retro_set_input_poll(poll);
	retro_set_input_state(input);
	retro_init();
	char path[4096];
	snprintf(path, sizeof path, "%s/test.exe", folder);
	struct retro_game_info game = { path, NULL, 0, NULL };
	unsigned baseline = 0;
	for (unsigned cycle = 0; cycle < 5; cycle++) {
		threaded = false;
		CHECK(retro_load_game(&game), "load generated content");
		CHECK(hw.context_reset && hw.context_destroy, "frontend received hardware callbacks");
		hw.context_reset();
		for (unsigned frame = 0; frame < 3; frame++) retro_run();
		retro_unload_game();
		hw.context_destroy();
		if (!threaded) { fprintf(stderr, "SKIP: no EGL shared renderer thread\n"); return 77; }
		// The first cycle warms the driver's own shader compiler/worker pool.
		if (!cycle) {
			usleep(100000);
			baseline = threads();
			continue;
		}
		unsigned count = threadsLeft(baseline);
		if (count > baseline) {
			fprintf(stderr, "FAIL: hardware renderer survived game unload (cycle %u: %u threads, baseline %u)\n", cycle, count, baseline);
			return 1;
		}
	}
	retro_deinit();
	makeCurrent(display, NULL, NULL, NULL);
	destroyContext(display, context);
	glesDestroy(frontend);
	const char* files[] = { "scph5501.bin", "test.exe" };
	for (unsigned i = 0; i < sizeof files / sizeof *files; i++) {
		snprintf(path, sizeof path, "%s/%s", folder, files[i]); unlink(path);
	}
	snprintf(path, sizeof path, "%s/arqPSX/cache", folder); rmdir(path);
	snprintf(path, sizeof path, "%s/arqPSX", folder); rmdir(path);
	rmdir(folder);
	puts("PASS: five hardware game unloads join the shared renderer thread before context destruction");
	return 0;
}
