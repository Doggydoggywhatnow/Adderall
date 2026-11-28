# Builds the Adderall program for Android: SDL3 as the shared library its Java
# glue loads (libSDL3.so), SDL3_ttf inside the program, and the program itself
# as libmain.so, the name SDLActivity looks for.
#
# Gradle passes in where SDL and SDL3_ttf were fetched to, and the version.
cmake_minimum_required(VERSION 3.16)
project(AdderallAndroid LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT ADDERALL_SDL_DIR OR NOT ADDERALL_TTF_DIR)
  message(FATAL_ERROR "Build this through Gradle (android/gradlew): it fetches SDL and SDL_ttf and tells CMake where they are.")
endif()
if(NOT ADDERALL_VERSION)
  set(ADDERALL_VERSION "0.0.0")
endif()

# The repository root: android/app/jni -> three levels up.
get_filename_component(ADDERALL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

# --- SDL3, shared ---------------------------------------------------------
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
# Not used by Adderall. (The rest of SDL stays at its defaults: its Java glue
# expects the whole library on the other side.)
set(SDL_GPU OFF CACHE BOOL "" FORCE)
set(SDL_VULKAN OFF CACHE BOOL "" FORCE)
add_subdirectory("${ADDERALL_SDL_DIR}" SDL)
# Alias targets only exist inside the directory that made them (see the root CMakeLists.txt).
if(NOT TARGET SDL3::SDL3)
  add_library(SDL3::SDL3 ALIAS SDL3-shared)
endif()
if(NOT TARGET SDL3::Headers)
  add_library(SDL3::Headers ALIAS SDL3_Headers)
endif()

# --- SDL3_ttf, static, with its own FreeType --------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SDLTTF_VENDORED ON CACHE BOOL "" FORCE)
set(SDLTTF_HARFBUZZ OFF CACHE BOOL "" FORCE)
set(SDLTTF_PLUTOSVG OFF CACHE BOOL "" FORCE)
set(SDLTTF_SAMPLES OFF CACHE BOOL "" FORCE)
set(SDLTTF_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${ADDERALL_TTF_DIR}" SDL_ttf)
if(TARGET SDL3_ttf::SDL3_ttf)
  set(ADDERALL_TTF_TARGET SDL3_ttf::SDL3_ttf)
else()
  set(ADDERALL_TTF_TARGET SDL3_ttf-static)
endif()

# --- Adderall ---------------------------------------------------------------
set(SRC "${ADDERALL_ROOT}/src")
add_library(main SHARED
  ${SRC}/date.c
  ${SRC}/raster.c
  ${SRC}/board.c
  ${SRC}/model.c
  ${SRC}/hotkeys.c
  ${SRC}/measure.c
  ${SRC}/map.c
  ${SRC}/format.c
  ${SRC}/platform.c
  ${SRC}/tz.c
  ${SRC}/store.c
  ${SRC}/touch.c
  ${SRC}/android.c
  ${SRC}/main.c
  ${SRC}/gfx.c
  ${SRC}/ui.c
  ${SRC}/app.c
)
target_include_directories(main PRIVATE "${ADDERALL_ROOT}/include" "${SRC}")
target_compile_definitions(main PRIVATE ADDERALL_VERSION="${ADDERALL_VERSION}")
target_compile_options(main PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(main PRIVATE ${ADDERALL_TTF_TARGET} SDL3::SDL3 m)
