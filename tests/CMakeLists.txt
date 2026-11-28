CMAKE_MINIMUM_REQUIRED(VERSION 3.22)
PROJECT(DescriptorAccessTests LANGUAGES C CXX)

SET(CMAKE_CXX_STANDARD 11)
SET(CMAKE_CXX_STANDARD_REQUIRED ON)
SET(CMAKE_CXX_EXTENSIONS OFF)
ENABLE_TESTING()

ADD_EXECUTABLE(descriptor_access_tests
 descriptor_access_tests.cpp
 ../common/descriptor.cpp
 ../common/ustring.cpp
 ../common/bstrlib/bstrlib.c
 ../common/bstrlib/bstrwrap.cpp
)
ADD_TEST(NAME descriptor_access COMMAND descriptor_access_tests)

IF(NOT TARGET UEFIExtract)
 ADD_SUBDIRECTORY(../UEFIExtract "${CMAKE_CURRENT_BINARY_DIR}/UEFIExtract")
ENDIF()
GET_TARGET_PROPERTY(extract_sources UEFIExtract SOURCES)
GET_TARGET_PROPERTY(extract_directory UEFIExtract SOURCE_DIR)
SET(parser_sources)
FOREACH(source IN LISTS extract_sources)
 GET_FILENAME_COMPONENT(name "${source}" NAME)
 IF(NOT name MATCHES "^(uefiextract_main\\.cpp|ffsdumper\\.cpp|uefidump\\.cpp|uefiextract\\.manifest)$")
  GET_FILENAME_COMPONENT(absolute_source "${source}" ABSOLUTE BASE_DIR "${extract_directory}")
  LIST(APPEND parser_sources "${absolute_source}")
 ENDIF()
ENDFOREACH()
ADD_LIBRARY(parser_test_support STATIC ${parser_sources} ../UEFIExtract/ffsdumper.cpp)
TARGET_COMPILE_DEFINITIONS(parser_test_support PUBLIC
 U_ENABLE_NVRAM_PARSING_SUPPORT U_ENABLE_ME_PARSING_SUPPORT
 U_ENABLE_FIT_PARSING_SUPPORT U_ENABLE_GUID_DATABASE_SUPPORT)
ADD_EXECUTABLE(descriptor_parser_tests descriptor_parser_tests.cpp)
TARGET_LINK_LIBRARIES(descriptor_parser_tests PRIVATE parser_test_support)
ADD_TEST(NAME descriptor_parser COMMAND descriptor_parser_tests)

ADD_EXECUTABLE(parser_regression_tests parser_regression_tests.cpp brotli_decoder_tests.c)
TARGET_LINK_LIBRARIES(parser_regression_tests PRIVATE parser_test_support)
ADD_TEST(NAME parser_regressions COMMAND parser_regression_tests "${CMAKE_CURRENT_BINARY_DIR}/regression-output")
SET_TESTS_PROPERTIES(parser_regressions PROPERTIES TIMEOUT 30)

ADD_EXECUTABLE(builder_regression_tests
 builder_regression_tests.cpp
 ../common/ffsops.cpp
 ../common/ffsbuilder.cpp
 ../common/ffscompress.cpp
 ../common/fiteditor.cpp
 ../common/LZMA/LzmaCompress.c
 ../common/LZMA/SDK/C/LzFind.c
 ../common/LZMA/SDK/C/LzmaEnc.c
 ../common/Tiano/EfiTianoCompress.c
 ../common/Tiano/EfiTianoCompressLegacy.c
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
)
TARGET_INCLUDE_DIRECTORIES(builder_regression_tests PRIVATE
 "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include"
 "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include/brotli"
)
TARGET_LINK_LIBRARIES(builder_regression_tests PRIVATE parser_test_support)
ADD_TEST(NAME builder_regressions COMMAND builder_regression_tests)
SET_TESTS_PROPERTIES(builder_regressions PROPERTIES TIMEOUT 60)
