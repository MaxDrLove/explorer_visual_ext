cmake_minimum_required(VERSION 3.28)
project(explorer_visual_ext VERSION 1.0.0 LANGUAGES C CXX)
set(EVE_COPYRIGHT "Copyright (c) 2026-2027 MaxDrLove. MIT License.")
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Use MSVC x64 and the Windows 11 SDK")
endif()

# Keep the build machine's paths (and so its user name) out of the binaries: __FILE__ and the WIL failure records lose the checkout and build prefixes.
foreach(prefix "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
  file(TO_NATIVE_PATH "${prefix}" native_prefix)
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${native_prefix}>")
endforeach()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
option(ENABLE_EXTRA_CODECS "Extra image codecs: EXR, KTX, XCF, Paint.NET, Affinity, CorelDRAW, EPS/AI, more RAW makers, HEIF/AVIF/JXL/DDS" ON)
option(ENABLE_EXTRA_3D "Extra 3D and CAD formats: glTF, FBX, Collada, USD, VRML, X3D, AMF, G-code, DXF, STEP, IGES" ON)
option(ENABLE_EBOOK "Books, comics and office documents: EPUB, MOBI, FB2, DjVu, ODF, CBZ/CBR/CB7/CBT" ON)

include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("/std:c++23" HAS_STD_23)
if(HAS_STD_23)
  set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "/std:c++23")
else()
  check_cxx_compiler_flag("/std:c++23preview" HAS_STD_PREVIEW)
  if(NOT HAS_STD_PREVIEW)
    message(FATAL_ERROR "Update MSVC v143 to a version with /std:c++23preview")
  endif()
  set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "/std:c++23preview")
endif()

include(FetchContent)
function(headers name repo revision)
  FetchContent_Declare(${name}
    URL "https://codeload.github.com/${repo}/zip/${revision}"
    SOURCE_SUBDIR header_only)
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
headers(wil microsoft/wil b6ec76a2d9a609897f25a7fa0a0bdf4238e94e35)
headers(stb nothings/stb 21866938dc8288aec83f31bb02e655a0d3847cd7)
headers(json nlohmann/json 65ee68451d8eb2b5f3a30b410476ab83deb3289b)
FetchContent_Declare(miniz URL https://codeload.github.com/richgel999/miniz/zip/174573d60290f447c13a2b1b3405de2b96e27d6c)
FetchContent_MakeAvailable(miniz)
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp")
add_library(visual_core STATIC ${CORE_SOURCES})
target_include_directories(visual_core PUBLIC src/core)
target_include_directories(visual_core SYSTEM PUBLIC "${wil_SOURCE_DIR}/include"
  PRIVATE "${stb_SOURCE_DIR}" "${json_SOURCE_DIR}/single_include")
target_compile_definitions(visual_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 PRIVATE
  ENABLE_EXTRA_CODECS=$<BOOL:${ENABLE_EXTRA_CODECS}>
  ENABLE_EXTRA_3D=$<BOOL:${ENABLE_EXTRA_3D}> ENABLE_EBOOK=$<BOOL:${ENABLE_EBOOK}>)
target_link_libraries(visual_core PUBLIC ole32 uuid windowscodecs shlwapi
  d2d1 dwrite d3d11 dxgi xmllite advapi32 mfplat mfreadwrite mfuuid delayimp PRIVATE miniz)
# Media Foundation is absent from Windows N editions: its DLLs load on the first call (media::available() checks first),
# so the extension itself still loads there.
target_link_options(visual_core INTERFACE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
target_precompile_headers(visual_core PRIVATE src/core/core.h)
# Optional third-party decoders live in cmake/modules/*.cmake (one file per feature, evaluated after visual_core exists).
file(GLOB MODULE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules/*.cmake")
foreach(module ${MODULE_FILES})
  include("${module}")
endforeach()

add_library(explorer_visual_ext SHARED src/shell/server.cpp src/shell/launcher.cpp src/shell/registration.cpp
  src/shell/explorer_visual_ext.def)
target_link_libraries(explorer_visual_ext PRIVATE visual_core propsys shell32 comctl32 msimg32 runtimeobject)
add_executable(eve-cli src/cli/main.cpp)
target_include_directories(eve-cli SYSTEM PRIVATE "${json_SOURCE_DIR}/single_include")
target_compile_definitions(eve-cli PRIVATE EVE_VERSION="${PROJECT_VERSION}")
target_link_libraries(eve-cli PRIVATE visual_core)
# The project version (and the license line) is stamped into both binaries as a VERSIONINFO resource.
function(eve_version_resource target file_type extension description)
  set(EVE_TARGET "${target}")
  set(EVE_FILE_TYPE "${file_type}")
  set(EVE_EXTENSION "${extension}")
  set(EVE_DESCRIPTION "${description}")
  configure_file(cmake/version.rc.in "${CMAKE_BINARY_DIR}/${target}_version.rc" @ONLY)
  target_sources(${target} PRIVATE "${CMAKE_BINARY_DIR}/${target}_version.rc")
endfunction()
eve_version_resource(explorer_visual_ext VFT_DLL .dll "Explorer Visual Ext thumbnail, Preview pane and property handlers")
eve_version_resource(eve-cli VFT_APP .exe "Explorer Visual Ext command-line renderer")
enable_testing()
file(GLOB TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/t_*.cpp")
add_executable(visual_core_tests tests/test_main.cpp ${TEST_SOURCES})
target_link_libraries(visual_core_tests PRIVATE visual_core miniz)
# The ~1,800 core tests are split over separate processes (tests/test_main.cpp --shard), so ctest -j runs them side by side.
set(EVE_TEST_SHARDS 6 CACHE STRING "Processes the core test suite is split over")
foreach(shard RANGE 1 ${EVE_TEST_SHARDS})
  add_test(NAME visual_core_tests_${shard}of${EVE_TEST_SHARDS} COMMAND visual_core_tests --shard ${shard}/${EVE_TEST_SHARDS})
endforeach()
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/test-profile/ExplorerVisualExt/config.json"
  CONTENT "{ \"language\": \"fr\", \".rs\": false, \".md\": true }\n")
add_test(NAME visual_cli_tests COMMAND "${CMAKE_COMMAND}" "-DCLI=$<TARGET_FILE:eve-cli>" "-DVERSION=${PROJECT_VERSION}"
  -P "${CMAKE_SOURCE_DIR}/tests/cli_tests.cmake")
add_executable(visual_shell_tests tests/shell_tests.cpp)
target_include_directories(visual_shell_tests PRIVATE src/shell)
target_link_libraries(visual_shell_tests PRIVATE visual_core propsys miniz)
add_dependencies(visual_shell_tests explorer_visual_ext)
add_test(NAME visual_shell_tests COMMAND "${CMAKE_COMMAND}"
  "-DTEST_EXE=$<TARGET_FILE:visual_shell_tests>" "-DDLL=$<TARGET_FILE:explorer_visual_ext>"
  -P "${CMAKE_SOURCE_DIR}/tests/shell_tests.cmake")
set_tests_properties(visual_shell_tests visual_cli_tests PROPERTIES
  ENVIRONMENT "LOCALAPPDATA=${CMAKE_BINARY_DIR}/test-profile")
foreach(target visual_core explorer_visual_ext eve-cli visual_core_tests visual_shell_tests)
  target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus /Zc:preprocessor)
endforeach()
# Release binaries: Control Flow Guard on every indirect call, and the CET shadow-stack flag, in the two shipped binaries
# and the library they share. Debug keeps the plain code so stepping stays simple.
foreach(target visual_core explorer_visual_ext eve-cli)
  target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:/guard:cf>")
endforeach()
foreach(target explorer_visual_ext eve-cli)
  target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:/GUARD:CF;/CETCOMPAT>")
endforeach()
install(TARGETS explorer_visual_ext eve-cli RUNTIME DESTINATION .)
foreach(dep wil stb miniz)
  install(FILES "${${dep}_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME "${dep}.txt")
endforeach()
install(FILES "${json_SOURCE_DIR}/LICENSE.MIT" DESTINATION licenses RENAME json.txt)
