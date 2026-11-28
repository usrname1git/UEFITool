CMAKE_MINIMUM_REQUIRED(VERSION 3.22)

PROJECT(UEFITool LANGUAGES C CXX)

SET(CMAKE_CXX_STANDARD 11)
SET(CMAKE_CXX_STANDARD_REQUIRED ON)
SET(CMAKE_CXX_EXTENSIONS OFF)

FIND_PACKAGE(Qt6 REQUIRED COMPONENTS Widgets)

SET(PROJECT_FORMS
 uefitool.ui
 searchdialog.ui
 hexviewdialog.ui
 gotobasedialog.ui
 gotoaddressdialog.ui
 )

SET(PROJECT_HEADERS 
 uefitool.h
 hexspinbox.h
 searchdialog.h
 hexviewdialog.h
 gotobasedialog.h
 gotoaddressdialog.h
)

SET(PROJECT_SOURCES 
 icons/uefitool.icns
 uefitool.rc
 uefitool_main.cpp
 uefitool.cpp
 searchdialog.cpp
 hexviewdialog.cpp
 hexlineedit.cpp
 ffsfinder.cpp
 hexspinbox.cpp
 ../common/fitparser.cpp
 ../common/guiddatabase.cpp
 ../common/nvram.cpp
 ../common/nvramparser.cpp
 ../common/meparser.cpp
 ../common/ffsops.cpp
 ../common/ffscompress.cpp
 ../common/fiteditor.cpp
 ../common/types.cpp
 ../common/descriptor.cpp
 ../common/ffs.cpp
 ../common/peimage.cpp
 ../common/utility.cpp
 ../common/ffsbuilder.cpp
 ../common/ffsparser.cpp
 ../common/amd_microcode.cpp
 ../common/ffsreport.cpp
 ../common/treeitem.cpp
 ../common/treemodel.cpp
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
 ../common/LZMA/SDK/C/CpuArch.c
 ../common/LZMA/SDK/C/Bra.c
 ../common/LZMA/SDK/C/Bra86.c
 ../common/LZMA/SDK/C/LzFind.c
 ../common/LZMA/SDK/C/LzmaDec.c
 ../common/LZMA/SDK/C/LzmaEnc.c
 ../common/Tiano/EfiTianoDecompress.c
 ../common/Tiano/EfiTianoCompress.c
 ../common/Tiano/EfiTianoCompressLegacy.c
 ../common/ustring.cpp
 ../common/digest/sha1.c
 ../common/digest/sha256.c
 ../common/digest/sha512.c
 ../common/digest/sm3.c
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
 ../common/generated/phoenix_evsa.cpp
 ../common/generated/phoenix_flm.cpp
 ../common/generated/intel_acbp_v1.cpp
 ../common/generated/intel_acbp_v2.cpp
 ../common/generated/intel_keym_v1.cpp
 ../common/generated/intel_keym_v2.cpp
 ../common/generated/intel_acm.cpp
 ../common/kaitai/kaitaistream.cpp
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

QT_ADD_RESOURCES(PROJECT_SOURCES 
 uefitool.qrc
)

ADD_DEFINITIONS(
 -DU_ENABLE_NVRAM_PARSING_SUPPORT
 -DU_ENABLE_ME_PARSING_SUPPORT
 -DU_ENABLE_FIT_PARSING_SUPPORT
 -DU_ENABLE_GUID_DATABASE_SUPPORT
)

SET_SOURCE_FILES_PROPERTIES(icons/uefitool.icns PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")

ADD_EXECUTABLE(UEFITool ${PROJECT_HEADERS} ${PROJECT_FORMS} ${PROJECT_SOURCES})

TARGET_INCLUDE_DIRECTORIES(UEFITool PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include/brotli")

TARGET_LINK_LIBRARIES(UEFITool PRIVATE Qt6::Widgets)

ADD_SUBDIRECTORY(QHexView)
TARGET_LINK_LIBRARIES(UEFITool PRIVATE QHexView)

IF(BUILD_TESTING AND BUILD_UI_TESTS)
 SET(DOCK_TEST_SOURCES ${PROJECT_SOURCES})
 LIST(FILTER DOCK_TEST_SOURCES EXCLUDE REGEX "uefitool_main\\.cpp$")
 ADD_EXECUTABLE(dock_layout_tests ../tests/dock_layout_tests.cpp ${PROJECT_HEADERS} ${PROJECT_FORMS} ${DOCK_TEST_SOURCES})
 TARGET_INCLUDE_DIRECTORIES(dock_layout_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include/brotli")
 TARGET_LINK_LIBRARIES(dock_layout_tests PRIVATE Qt6::Widgets QHexView)
 IF(TARGET Qt6::QOffscreenIntegrationPlugin)
  QT_IMPORT_PLUGINS(dock_layout_tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
 ENDIF()
 SET_TARGET_PROPERTIES(dock_layout_tests PROPERTIES AUTOMOC ON AUTOUIC ON)
 ADD_TEST(NAME dock_layout COMMAND dock_layout_tests)
 IF(WIN32)
  SET_TESTS_PROPERTIES(dock_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows" TIMEOUT 30)
 ELSE()
  SET_TESTS_PROPERTIES(dock_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
 ENDIF()

 ADD_EXECUTABLE(editor_ui_tests ../tests/editor_ui_tests.cpp ${PROJECT_HEADERS} ${PROJECT_FORMS} ${DOCK_TEST_SOURCES})
 TARGET_INCLUDE_DIRECTORIES(editor_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include" "${CMAKE_CURRENT_SOURCE_DIR}/../common/brotli/include/brotli")
 TARGET_LINK_LIBRARIES(editor_ui_tests PRIVATE Qt6::Widgets QHexView)
 IF(TARGET Qt6::QOffscreenIntegrationPlugin)
  QT_IMPORT_PLUGINS(editor_ui_tests INCLUDE Qt6::QOffscreenIntegrationPlugin)
 ENDIF()
 SET_TARGET_PROPERTIES(editor_ui_tests PROPERTIES AUTOMOC ON AUTOUIC ON)
 ADD_TEST(NAME editor_ui COMMAND editor_ui_tests)
 IF(WIN32)
  SET_TESTS_PROPERTIES(editor_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows" TIMEOUT 30)
 ELSE()
  SET_TESTS_PROPERTIES(editor_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
 ENDIF()
ENDIF()

SET_TARGET_PROPERTIES(UEFITool PROPERTIES
 WIN32_EXECUTABLE ON
 MACOSX_BUNDLE ON
 MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
 AUTOMOC ON
 AUTOUIC ON
)

IF(UNIX AND (NOT APPLE) AND (NOT CYGWIN))
 SET_TARGET_PROPERTIES(UEFITool PROPERTIES OUTPUT_NAME uefitool)
 INSTALL(FILES icons/uefitool_16x16.png   DESTINATION share/icons/hicolor/16x16/apps   RENAME uefitool.png)
 INSTALL(FILES icons/uefitool_32x32.png   DESTINATION share/icons/hicolor/32x32/apps   RENAME uefitool.png)
 INSTALL(FILES icons/uefitool_64x64.png   DESTINATION share/icons/hicolor/64x64/apps   RENAME uefitool.png)
 INSTALL(FILES icons/uefitool_128x128.png DESTINATION share/icons/hicolor/128x128/apps RENAME uefitool.png)
 INSTALL(FILES icons/uefitool_256x256.png DESTINATION share/icons/hicolor/256x256/apps RENAME uefitool.png)
 INSTALL(FILES icons/uefitool_512x512.png DESTINATION share/icons/hicolor/512x512/apps RENAME uefitool.png)
 INSTALL(FILES uefitool.desktop DESTINATION share/applications)
ENDIF()

INSTALL(TARGETS UEFITool BUNDLE DESTINATION "/Applications" )
