CMAKE_MINIMUM_REQUIRED(VERSION 3.22)

PROJECT(UEFIReplace LANGUAGES C CXX)

SET(CMAKE_CXX_STANDARD 11)
SET(CMAKE_CXX_STANDARD_REQUIRED ON)
SET(CMAKE_CXX_EXTENSIONS OFF)

SET(PROJECT_SOURCES
 uefireplace_main.cpp
 uefireplace.cpp
 ../common/guiddatabase.cpp
 ../common/types.cpp
 ../common/filesystem.cpp
 ../common/descriptor.cpp
 ../common/ffs.cpp
 ../common/nvram.cpp
 ../common/nvramparser.cpp
 ../common/meparser.cpp
 ../common/ffsparser.cpp
 ../common/ffsops.cpp
 ../common/ffsbuilder.cpp
 ../common/ffscompress.cpp
 ../common/fiteditor.cpp
 ../common/amd_microcode.cpp
 ../common/fitparser.cpp
 ../common/ffsreport.cpp
 ../common/peimage.cpp
 ../common/treeitem.cpp
 ../common/treemodel.cpp
 ../common/utility.cpp
 ../common/brotli/common/constants.c
 ../common/brotli/common/context.c
 ../common/brotli/common/dictionary.c
 ../common/brotli/common/platform.c
 ../common/brotli/common/shared_dictionary.c
 ../common/brotli/common/transform.c
 ../common/brotli/dec/bit_reader.c
 ../common/brotli/dec/decode.c
 ../common/brotli/dec/huffman.c
 ../common/brotli/dec/prefix.c
 ../common/brotli/dec/state.c
 ../common/brotli/dec/static_init.c
 ../common/brotli/enc/backward_references.c
 ../common/brotli/enc/backward_references_hq.c
 ../common/brotli/enc/bit_cost.c
 ../common/brotli/enc/block_splitter.c
 ../common/brotli/enc/brotli_bit_stream.c
 ../common/brotli/enc/cluster.c
 ../common/brotli/enc/command.c
 ../common/brotli/enc/compound_dictionary.c
 ../common/brotli/enc/compress_fragment.c
 ../common/brotli/enc/compress_fragment_two_pass.c
 ../common/brotli/enc/dictionary_hash.c
 ../common/brotli/enc/encode.c
 ../common/brotli/enc/encoder_dict.c
 ../common/brotli/enc/entropy_encode.c
 ../common/brotli/enc/fast_log.c
 ../common/brotli/enc/histogram.c
 ../common/brotli/enc/literal_cost.c
 ../common/brotli/enc/memory.c
 ../common/brotli/enc/metablock.c
 ../common/brotli/enc/static_dict.c
 ../common/brotli/enc/static_dict_lut.c
 ../common/brotli/enc/static_init.c
 ../common/brotli/enc/utf8_util.c
 ../common/LZMA/LzmaCompress.c
 ../common/LZMA/LzmaDecompress.c
 ../common/LZMA/SDK/C/Bra.c
 ../common/LZMA/SDK/C/Bra86.c
 ../common/LZMA/SDK/C/CpuArch.c
 ../common/LZMA/SDK/C/LzFind.c
 ../common/LZMA/SDK/C/LzmaDec.c
 ../common/LZMA/SDK/C/LzmaEnc.c
 ../common/Tiano/EfiTianoDecompress.c
 ../common/Tiano/EfiTianoCompress.c
 ../common/Tiano/EfiTianoCompressLegacy.c
 ../common/ustring.cpp
 ../common/bstrlib/bstrlib.c
 ../common/bstrlib/bstrwrap.cpp
 ../common/generated/ami_nvar.cpp
 ../common/generated/apple_sysf.cpp
 ../common/generated/dell_dvar.cpp
 ../common/generated/edk2_vss.cpp
 ../common/generated/edk2_vss2.cpp
 ../common/generated/edk2_ftw.cpp
 ../common/generated/insyde_fdc.cpp
 ../common/generated/insyde_fdm.cpp
 ../common/generated/ms_slic_marker.cpp
 ../common/generated/ms_slic_pubkey.cpp
 ../common/generated/phoenix_flm.cpp
 ../common/generated/phoenix_evsa.cpp
 ../common/generated/intel_acbp_v1.cpp
 ../common/generated/intel_acbp_v2.cpp
 ../common/generated/intel_keym_v1.cpp
 ../common/generated/intel_keym_v2.cpp
 ../common/generated/intel_acm.cpp
 ../common/kaitai/kaitaistream.cpp
 ../common/digest/sha1.c
 ../common/digest/sha256.c
 ../common/digest/sha512.c
 ../common/digest/sm3.c
 ../common/zlib/adler32.c
 ../common/zlib/compress.c
 ../common/zlib/crc32.c
 ../common/zlib/deflate.c
 ../common/zlib/gzclose.c
 ../common/zlib/gzlib.c
 ../common/zlib/gzread.c
 ../common/zlib/gzwrite.c
 ../common/zlib/inflate.c
 ../common/zlib/infback.c
 ../common/zlib/inftrees.c
 ../common/zlib/inffast.c
 ../common/zlib/trees.c
 ../common/zlib/uncompr.c
 ../common/zlib/zutil.c
)

ADD_DEFINITIONS(
 -DU_ENABLE_NVRAM_PARSING_SUPPORT
 -DU_ENABLE_ME_PARSING_SUPPORT
 -DU_ENABLE_FIT_PARSING_SUPPORT
 -DU_ENABLE_GUID_DATABASE_SUPPORT
)

ADD_EXECUTABLE(UEFIReplace ${PROJECT_SOURCES})
TARGET_INCLUDE_DIRECTORIES(UEFIReplace PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include/brotli")

IF(UNIX)
 SET_TARGET_PROPERTIES(UEFIReplace PROPERTIES OUTPUT_NAME uefireplace)
ENDIF()

INSTALL(
 TARGETS UEFIReplace
 RUNTIME DESTINATION bin
)
