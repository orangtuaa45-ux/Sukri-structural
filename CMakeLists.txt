cmake_minimum_required(VERSION 3.22)
project(BEStructural LANGUAGES CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT ANDROID)
  message(FATAL_ERROR "Build with the Android NDK toolchain (arm64-v8a). See CONTRIBUTING.md.")
endif()

set(PL_SDK "${CMAKE_CURRENT_SOURCE_DIR}/vendor/preloader-android")
if(NOT EXISTS "${PL_SDK}/CMakeLists.txt")
  message(FATAL_ERROR "Preloader SDK missing: run `git submodule update --init`.")
endif()
add_subdirectory("${PL_SDK}" "${CMAKE_BINARY_DIR}/_preloader")

set(BLOCK_MAP "${CMAKE_CURRENT_SOURCE_DIR}/data/java_to_bedrock.tsv.gz")
configure_file(src/block_map_data.S.in "${CMAKE_BINARY_DIR}/block_map_data.S" @ONLY)
set_property(SOURCE "${CMAKE_BINARY_DIR}/block_map_data.S" APPEND PROPERTY OBJECT_DEPENDS "${BLOCK_MAP}")

add_library(BEStructural SHARED src/main.cpp src/nbt.cpp src/mcstructure.cpp src/library.cpp src/materials_panel.cpp src/waila.cpp
            src/mesh.cpp src/hologram.cpp src/textured.cpp src/easyplace.cpp src/gzip.cpp src/blockmap.cpp src/litematic.cpp
            src/zipfile.cpp src/image.cpp src/atlas.cpp src/texresolve.cpp src/glquads.cpp src/icons.cpp src/skin.cpp src/skin_core.cpp
            "${CMAKE_BINARY_DIR}/block_map_data.S")
# Header-only helpers the preloader SDK already fetches: JSON for the game's texture lists, stb_image for its pictures.
FetchContent_GetProperties(nlohmann_json)
FetchContent_GetProperties(lunasvg)
target_include_directories(BEStructural PRIVATE src "${nlohmann_json_SOURCE_DIR}/include" "${lunasvg_SOURCE_DIR}/plutovg/source" "${lunasvg_SOURCE_DIR}/plutovg/include")
find_library(gles-lib GLESv3 REQUIRED)
find_library(egl-lib EGL REQUIRED)
target_link_libraries(BEStructural PRIVATE preloader lunasvg::lunasvg log z ${gles-lib} ${egl-lib})
target_compile_options(BEStructural PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-O2 -fvisibility=hidden -fvisibility-inlines-hidden -Wall>)
# 16 KB pages are required on newer Android devices.
target_link_options(BEStructural PRIVATE -Wl,--gc-sections -Wl,-z,max-page-size=16384 -Wl,--exclude-libs,ALL -s)
