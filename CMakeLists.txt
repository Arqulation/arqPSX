cmake_minimum_required(VERSION 3.13)
project(arqPSX C)

# A Mac builds for the other kind of Mac too: the processor asked for, not this one's (one at a time)
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
	set(CMAKE_SYSTEM_PROCESSOR ${CMAKE_OSX_ARCHITECTURES})
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

# Arqulators, from the arqulators submodule (git submodule update --init): the discs and archives
# (disc.h, archive.h) with libchdr, the code generators, libretro's pieces, gfx and the app
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/CMakeLists.txt)
	message(FATAL_ERROR "arqPSX builds with the arqulators submodule: git submodule update --init")
endif()
# (lrshot, which runs any libretro core headless, beside psxrun)
set(ARQULATORS_TOOLS ON)
# zlib built in (deps/zlib, static) rather than the system's libz.so.1, so the core and the app load
# on a system that hasn't one
set(ARQULATORS_STATIC_ZLIB ON CACHE BOOL "" FORCE)
add_subdirectory(arqulators)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
	set(JIT_SOURCE src/jit.c src/jit/x64/backend.c src/jit/ops/backend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
	set(JIT_SOURCE src/jit.c src/jit/a64/backend.c src/jit/ops/backend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
	set(JIT_SOURCE src/jit.c src/jit/a32/backend.c src/jit/ops/backend.c)
else()
	set(JIT_SOURCE src/jit/nojit.c)
endif()
# arq_psx, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake
option(ARQ_PSX_APP "Build arq_psx, the standalone SDL2 app" OFF)

add_library(arq_psx STATIC
	src/bios-image.c
	src/bus.c
	src/cdrom.c
	src/disc-ahead.c
	src/cheat.c
	src/cpu.c
	src/dma.c
	src/gles.c
	src/glr.c
	src/gpu.c
	src/gte.c
	src/mdec.c
	src/pgxp/pgxp_cpu.c
	src/pgxp/pgxp_gpu.c
	src/pgxp/pgxp_gte.c
	src/pgxp/pgxp_main.c
	src/pgxp/pgxp_mem.c
	src/pgxp/pgxp_value.c
	${JIT_SOURCE}
	src/psx.c
	src/sio.c
	src/texrep.c
	src/spu.c
	src/timers.c
	src/arcade/archive.c
	src/arcade/atapi.c
	src/arcade/board.c
	src/arcade/cartridge.c
	src/arcade/chips11.c
	src/arcade/digital.c
	src/arcade/namcos11.c
	src/arcade/namcos12.c
	src/arcade/zn.c src/arcade/gnet.c
	src/arcade/twinkle.c src/arcade/twsound.c src/arcade/rf5c400.c src/arcade/scsi.c
	src/arcade/gv.c src/arcade/gq.c src/arcade/gqsound.c src/arcade/eeprom93.c src/arcade/flash.c src/arcade/namcos10.c src/arcade/ns10crypt.c src/arcade/tmp95c061.c src/arcade/ns10mp3.c
	src/arcade/znqsound.c src/arcade/znfm.c src/arcade/znzoom.c src/arcade/zn68k.c src/arcade/znfifo.c src/arcade/zndisk.c src/arcade/znrax.c
	src/arcade/qsoundstand.c
	src/arcade/jvs.c src/arcade/pdrive.c src/arcade/lane.c src/arcade/cdxa.c src/arcade/sh7014.c
	src/arcade/namco.c
	src/arcade/reader.c
	src/arcade/sets.c
	src/arcade/sys573.c src/arcade/line.c src/arcade/motion.c src/arcade/msu.c
	src/arcade/x76.c
)
target_include_directories(arq_psx PUBLIC src)
# The arcade boards' sets (src/arcade): their zips and 7z read with miniz and the LZMA SDK's 7z decoder
target_include_directories(arq_psx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/deps)
# PGXP (Beetle PSX's pgxp/) logs through libretro's log interface; texture replacement writes PNGs with
# libchdr's miniz
target_include_directories(arq_psx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/deps/libchdr/deps/miniz-3.1.1)
find_package(Threads REQUIRED)
target_link_libraries(arq_psx PUBLIC arqulators-disc arqulators-emit arqulators-libretro arqulators-archive arqulators-common arqulators-m37702 arqulators-c352 arqulators-h8 arqulators-tlcs900 arqulators-z80 arqulators-qsound arqulators-opnb arqulators-mn10200 arqulators-zoom arqulators-m68k arqulators-ymf271 arqulators-ymz280b arqulators-k054539 arqulators-ata arqulators-adsp21xx arqulators-ay8910 miniz m Threads::Threads ${CMAKE_DL_LIBS})
target_compile_options(arq_psx PRIVATE -O2)
# Hidden: inside the libretro core its functions call each other directly, not through the PLT
set_target_properties(arq_psx PROPERTIES C_VISIBILITY_PRESET hidden)
# GCC's -O2 cost model won't vectorize the scanline output's 16- to 32-bit widening
set_source_files_properties(src/gpu.c src/cdrom.c PROPERTIES COMPILE_OPTIONS $<$<C_COMPILER_ID:GNU>:-fvect-cost-model=dynamic>)

# The GPU renderer (src/glr.c) draws with Arqulators' gfx on Vulkan or GL (arqulators/cmake/gfx.cmake). Its
# shaders are compiled to SPIR-V, and to GLSL for GL, during the build. gfx needs C++ for AMD's Vulkan Memory
# Allocator.
enable_language(CXX)
include(arqulators/cmake/gfx.cmake)
arqulators_gfx()
arqulators_spirv(arq_psx src/shaders/draw.vert src/shaders/draw.frag src/shaders/blit.vert src/shaders/blit.frag)
# draw.frag built a second time as fetch_draw.frag.h, reading VRAM's image under each pixel it draws
# (framebuffer fetch)
arqulators_spirv(arq_psx src/shaders/draw.frag DEFINES FETCH PREFIX fetch_)
target_link_libraries(arq_psx PUBLIC arqulators-gfx)
set(ARQ_PSX_LINKER_LANGUAGE CXX)

add_executable(psxrun tests/psxrun.c)
set_target_properties(psxrun PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
target_include_directories(psxrun PRIVATE libretro)
target_link_libraries(psxrun arq_psx)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	target_link_libraries(psxrun rt)
endif()

# The version is written in three files: no build may have one of them left behind
file(STRINGS app.cmake version_app REGEX "^set\\(APP_VERSION ")
file(STRINGS libretro/libretro.c version_core REGEX "library_version = ")
file(STRINGS libretro/arq_psx_libretro.info version_info REGEX "^display_version = ")
string(REGEX REPLACE "^set\\(APP_VERSION (.*)\\)$" "\\1" version_app "${version_app}")
if(NOT version_core MATCHES "= \"${version_app}\"" OR NOT version_info MATCHES "= \"${version_app}\"")
	message(FATAL_ERROR "app.cmake, libretro.c and arq_psx_libretro.info don't have the same version")
endif()
add_library(arq_psx_libretro SHARED libretro/libretro.c libretro/arcade.c)
target_link_libraries(arq_psx_libretro arq_psx arqulators-libretro)
set_target_properties(arq_psx_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
# Only retro_* leaves the core: what the libraries linked in it define (zlib's functions among them) would
# otherwise be exported too, and the frontend's own of the same name could be called instead
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_psx_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
elseif(NOT WIN32)
	target_link_options(arq_psx_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# A public-libretro-API regression using generated test ROMs (no user BIOS or games).
add_executable(bios-options-test EXCLUDE_FROM_ALL tests/bios-options.c)
target_include_directories(bios-options-test PRIVATE libretro)
target_link_libraries(bios-options-test PRIVATE arq_psx_libretro)

add_executable(controller-options-test EXCLUDE_FROM_ALL tests/controller-options.c)
target_include_directories(controller-options-test PRIVATE libretro)
target_link_libraries(controller-options-test PRIVATE arq_psx_libretro arq_psx)
set_target_properties(controller-options-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

add_executable(gpu-progressive-test EXCLUDE_FROM_ALL tests/gpu-progressive.c)
target_link_libraries(gpu-progressive-test PRIVATE arq_psx)
set_target_properties(gpu-progressive-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_executable(gpu-threads-test EXCLUDE_FROM_ALL tests/gpu-threads.c)
target_link_libraries(gpu-threads-test PRIVATE arq_psx)
set_target_properties(gpu-threads-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_executable(spu-timing-test EXCLUDE_FROM_ALL tests/spu-timing.c)
target_link_libraries(spu-timing-test PRIVATE arq_psx)
set_target_properties(spu-timing-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

add_executable(spu-batch-test EXCLUDE_FROM_ALL tests/spu-batch.c)
target_link_libraries(spu-batch-test PRIVATE arq_psx)
set_target_properties(spu-batch-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

add_executable(disc-ahead-test EXCLUDE_FROM_ALL tests/disc-ahead.c)
target_link_libraries(disc-ahead-test PRIVATE arq_psx)
set_target_properties(disc-ahead-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_executable(state-layout-test EXCLUDE_FROM_ALL tests/state-layout.c)
target_link_libraries(state-layout-test PRIVATE arq_psx)
set_target_properties(state-layout-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

add_executable(cheat-code-test EXCLUDE_FROM_ALL tests/cheat-code.c)
target_link_libraries(cheat-code-test PRIVATE arq_psx)
set_target_properties(cheat-code-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
	add_executable(hardware-unload-test EXCLUDE_FROM_ALL tests/hardware-unload.c)
	target_include_directories(hardware-unload-test PRIVATE libretro)
	target_link_libraries(hardware-unload-test PRIVATE arq_psx_libretro arq_psx)
	set_target_properties(hardware-unload-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
	add_executable(jit-handlers-test EXCLUDE_FROM_ALL tests/jit-handlers.c)
	target_link_libraries(jit-handlers-test PRIVATE arq_psx)
	set_target_properties(jit-handlers-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
endif()

if(ARQ_PSX_APP)
	set(APP_VULKAN_ARGS)
	if(ARQ_PSX_LINKER_LANGUAGE STREQUAL "CXX")
		set(APP_VULKAN_ARGS VULKAN_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/deps/vulkan/include)
	endif()
	arqulators_app(arq_psx-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/arcade.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_psx arqulators-libretro ${APP_VULKAN_ARGS})
	set_target_properties(arq_psx-app PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
	if(ARQ_PSX_LINKER_LANGUAGE STREQUAL "CXX" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
		# Find SDL the same way arqulators_app does, since arqulators_app doesn't pass on what it found.
		if(NOT SDL2_LIBRARY)
			find_package(PkgConfig REQUIRED)
			pkg_check_modules(SDL2 REQUIRED sdl2)
			set(SDL2_LIBRARY ${SDL2_LINK_LIBRARIES})
		endif()
		add_executable(vulkan-frontend-test EXCLUDE_FROM_ALL tests/vulkan-frontend.c
			arqulators/app/hw.c arqulators/app/vulkan.c)
		target_include_directories(vulkan-frontend-test PRIVATE
			$<TARGET_PROPERTY:arq_psx-app,INCLUDE_DIRECTORIES>)
		target_compile_definitions(vulkan-frontend-test PRIVATE ARQULATORS_APP_VULKAN)
		target_link_libraries(vulkan-frontend-test PRIVATE arq_psx arqulators-libretro arqulators-archive ${SDL2_LIBRARY} ZLIB::ZLIB)
		set_target_properties(vulkan-frontend-test PROPERTIES LINKER_LANGUAGE CXX)
	endif()
endif()

add_executable(openbios-card-test EXCLUDE_FROM_ALL tests/openbios-card.c)
target_link_libraries(openbios-card-test PRIVATE arq_psx)
set_target_properties(openbios-card-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})

enable_testing()
add_test(NAME bios-options COMMAND bios-options-test)
add_test(NAME controller-options COMMAND controller-options-test)
add_test(NAME gpu-progressive COMMAND gpu-progressive-test)
add_test(NAME gpu-threads COMMAND gpu-threads-test)
add_test(NAME spu-timing COMMAND spu-timing-test)
add_test(NAME spu-batch COMMAND spu-batch-test)
add_test(NAME disc-ahead COMMAND disc-ahead-test)
add_test(NAME state-layout COMMAND state-layout-test)
add_test(NAME cheat-code COMMAND cheat-code-test)
if(TARGET hardware-unload-test)
	add_test(NAME hardware-unload COMMAND hardware-unload-test)
	set_tests_properties(hardware-unload PROPERTIES ENVIRONMENT EGL_PLATFORM=surfaceless SKIP_RETURN_CODE 77)
endif()
foreach(card_case card-patch-boundary patch-diagnostics exceptions exe-stack format failure transfer checksum rename load allocation chain recovery remapping load-removal api kernel load-change browser browser-icons audio devices change callback repair metadata metadata-ambiguous)
	add_test(NAME openbios-card-${card_case} COMMAND openbios-card-test ${card_case})
endforeach()

add_executable(cd-speed-test EXCLUDE_FROM_ALL tests/cd-speed.c)
target_include_directories(cd-speed-test PRIVATE libretro)
target_link_libraries(cd-speed-test PRIVATE arq_psx_libretro arq_psx)
set_target_properties(cd-speed-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_test(NAME cd-speed COMMAND cd-speed-test)

add_test(NAME openbios-cd-speed COMMAND openbios-card-test cdread)

add_executable(delay-slot-exception-test EXCLUDE_FROM_ALL tests/delay-slot-exception.c)
target_link_libraries(delay-slot-exception-test PRIVATE arq_psx)
set_target_properties(delay-slot-exception-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_test(NAME delay-slot-exception COMMAND delay-slot-exception-test)

# Loaded states brought into range, and saved again the same. The CD-ROM's, SPU's and MDEC's sources are
# built into the test (tests/state-check-*.c), in place of the library's, to find their fields in a state.
add_executable(state-check-test EXCLUDE_FROM_ALL tests/state-check.c tests/state-check-cdrom.c tests/state-check-spu.c
	tests/state-check-mdec.c)
target_link_libraries(state-check-test PRIVATE arq_psx)
set_target_properties(state-check-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
foreach(state_case cpu-load-register cdrom-sector-pipe cdrom-command mdec-quant-index spu-decode-position spu-reverb-position
	gpu-lines round-trip)
	add_test(NAME state-check-${state_case} COMMAND state-check-test ${state_case})
endforeach()

# A state loaded in a machine just started shows the picture that was there from its first frame, interlaced too
add_executable(state-picture-test EXCLUDE_FROM_ALL tests/state-picture.c)
target_link_libraries(state-picture-test PRIVATE arq_psx)
set_target_properties(state-picture-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_test(NAME state-picture COMMAND state-picture-test)

# The recompiler against the interpreter on random programs (not on a host without a recompiler)
if(NOT JIT_SOURCE STREQUAL src/jit/nojit.c)
	add_executable(jit-diff-test EXCLUDE_FROM_ALL tests/jit-diff.c)
	target_link_libraries(jit-diff-test PRIVATE arq_psx)
	set_target_properties(jit-diff-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
	# (the three recompilers: x86-64, AArch64 and ARMv7)
	if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|aarch64|arm64|arm.*)$")
		add_test(NAME jit-diff COMMAND jit-diff-test 3000)
		# (and at other CPU clocks: the ZN-2 boards', and the option's slowest)
		add_test(NAME jit-diff-148 COMMAND ${CMAKE_COMMAND} -E env DIFF_CLOCK=148 $<TARGET_FILE:jit-diff-test> 1500)
		add_test(NAME jit-diff-50 COMMAND ${CMAKE_COMMAND} -E env DIFF_CLOCK=50 $<TARGET_FILE:jit-diff-test> 1500)
	endif()
endif()

# The loop without the recompiler against cpuStep on random programs
add_executable(loop-diff-test EXCLUDE_FROM_ALL tests/loop-diff.c)
target_link_libraries(loop-diff-test PRIVATE arq_psx)
set_target_properties(loop-diff-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
add_test(NAME loop-diff COMMAND loop-diff-test 20000)

# The arcade sets' loader on sets the player has (tests/arcade-sets.c): nothing is run
add_executable(arcade-sets-test EXCLUDE_FROM_ALL tests/arcade-sets.c)
target_link_libraries(arcade-sets-test PRIVATE arq_psx)
set_target_properties(arcade-sets-test PROPERTIES LINKER_LANGUAGE ${ARQ_PSX_LINKER_LANGUAGE})
