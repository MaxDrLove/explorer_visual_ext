# WOFF2 web-font decoder (google/woff2) on top of the Brotli decoder (google/brotli); no encoders are built.
# Use it through <woff2/decode.h> (ConvertWOFF2ToTTF) or <brotli/decode.h> (BrotliDecoderDecompress and friends).
headers(woff2 google/woff2 116d85cea28f27754acda0d0469ff8c0cc92e593)     # master after v1.0.3 (decoder hardening)
headers(brotli google/brotli db24a98aed38a16de78cc05ca15cdd8dc2a0d92d)   # v1.2.1 (decoder out-of-bounds write fix)
file(GLOB EVE_BROTLI_SOURCES "${brotli_SOURCE_DIR}/c/common/*.c" "${brotli_SOURCE_DIR}/c/dec/*.c")
set(EVE_WOFF2_SOURCES
    "${woff2_SOURCE_DIR}/src/woff2_dec.cc" "${woff2_SOURCE_DIR}/src/woff2_common.cc"
    "${woff2_SOURCE_DIR}/src/woff2_out.cc" "${woff2_SOURCE_DIR}/src/table_tags.cc"
    "${woff2_SOURCE_DIR}/src/variable_length.cc")
add_library(eve_woff2 STATIC ${EVE_BROTLI_SOURCES} ${EVE_WOFF2_SOURCES})
target_include_directories(eve_woff2 SYSTEM PUBLIC "${woff2_SOURCE_DIR}/include" "${brotli_SOURCE_DIR}/c/include")
target_include_directories(eve_woff2 PRIVATE "${woff2_SOURCE_DIR}/src")
target_compile_options(eve_woff2 PRIVATE /W0)
target_link_libraries(visual_core PRIVATE eve_woff2)
install(FILES "${woff2_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME woff2.txt)     # MIT
install(FILES "${brotli_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME brotli.txt)   # MIT
