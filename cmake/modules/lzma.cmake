# LZMA SDK (the public-domain C decoders of 7-Zip): .7z listing, .xz/.txz streaming and .cb7 cover extraction.
# Decoders only (LZMA, LZMA2, copy, BCJ/BCJ2/Delta and branch filters, XZ container, CRC32/CRC64/SHA-256); there is no
# encoder, no multithreading and no PPMd/BZip2/AES. Reach it through <7z.h>/<Xz.h> from sevenzip_archive.cpp and lzma_xz.cpp only.
headers(lzma ip7z/7zip c1cca6e5e2f62b5db537c5ab7c2d918e6718cc9b)   # 7-Zip 26.07 (includes the 2026 XZ/7z hardening fixes)
set(EVE_LZMA_SOURCES
  7zArcIn.c 7zBuf.c 7zBuf2.c 7zCrc.c 7zCrcOpt.c 7zDec.c 7zStream.c Alloc.c Bcj2.c Bra.c Bra86.c BraIA64.c CpuArch.c
  Delta.c Lzma2Dec.c LzmaDec.c Sha256.c Sha256Opt.c Xz.c XzCrc64.c XzCrc64Opt.c XzDec.c XzIn.c)
list(TRANSFORM EVE_LZMA_SOURCES PREPEND "${lzma_SOURCE_DIR}/C/")
add_library(eve_lzma STATIC ${EVE_LZMA_SOURCES})
target_include_directories(eve_lzma SYSTEM PUBLIC "${lzma_SOURCE_DIR}/C")
target_compile_definitions(eve_lzma PUBLIC Z7_ST)
target_compile_options(eve_lzma PRIVATE /W0)
target_link_libraries(visual_core PRIVATE eve_lzma)
install(FILES "${lzma_SOURCE_DIR}/DOC/7zC.txt" DESTINATION licenses RENAME lzma-sdk.txt)   # public-domain notice
