# Zstandard decoder (decompression only): .zst/.tzst listings, zstd-compressed .blend files and Parquet zstd pages.
# Use it through <zstd.h> (ZSTD_decompressStream and friends); there is no compressor in the build.
headers(zstd facebook/zstd f8745da6ff1ad1e7bab384bd1f9d742439278e99)   # v1.5.7
file(GLOB EVE_ZSTD_SOURCES "${zstd_SOURCE_DIR}/lib/common/*.c" "${zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(eve_zstd STATIC ${EVE_ZSTD_SOURCES})
target_include_directories(eve_zstd SYSTEM PUBLIC "${zstd_SOURCE_DIR}/lib")
target_compile_definitions(eve_zstd PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0 DYNAMIC_BMI2=0)
target_compile_options(eve_zstd PRIVATE /W0)
target_link_libraries(visual_core PRIVATE eve_zstd)
install(FILES "${zstd_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME zstd.txt)   # BSD option of the dual license
