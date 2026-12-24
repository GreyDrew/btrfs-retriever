cmake_minimum_required(VERSION 3.20...3.31)
project(btrfs-retriever VERSION 1.0.0 LANGUAGES CXX)

option(BTRFS_RETRIEVER_BUILD_TESTS "Build the tests" ON)
option(BTRFS_RETRIEVER_WERROR "Treat warnings as errors" OFF)
option(BTRFS_RETRIEVER_SANITIZE "Build with address and undefined-behaviour sanitizers" OFF)
option(BTRFS_RETRIEVER_BUILD_GUI "Build the Qt6 GUI application" OFF)
# The GUI can check GitHub for a newer release. Turn this OFF for a build that must contain no
# network code at all (the Microsoft Store package): the Updates button, the Help entry and
# the Qt Network dependency are then left out.
option(BTRFS_RETRIEVER_UPDATE_CHECK "GUI: include the check for a newer release" ON)
option(BTRFS_RETRIEVER_NSIS_PER_USER "Windows NSIS installer: per-user install, no administrator rights" ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
find_package(OpenSSL REQUIRED)
find_package(SQLite3 REQUIRED)

add_library(btrfs_retriever_options INTERFACE)
if(MSVC)
    target_compile_options(btrfs_retriever_options INTERFACE /W4 /permissive- /Zc:__cplusplus)
    if(BTRFS_RETRIEVER_WERROR)
        target_compile_options(btrfs_retriever_options INTERFACE /WX)
    endif()
else()
    target_compile_options(btrfs_retriever_options INTERFACE -Wall -Wextra -Wpedantic)
    if(BTRFS_RETRIEVER_WERROR)
        target_compile_options(btrfs_retriever_options INTERFACE -Werror)
    endif()
    if(BTRFS_RETRIEVER_SANITIZE)
        target_compile_options(btrfs_retriever_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(btrfs_retriever_options INTERFACE -fsanitize=address,undefined)
    endif()
endif()

# Optional compression libraries for recovered file data. A missing library means
# extents using it are reported as unreadable, never guessed.
set(BFR_COMPRESSION_SUMMARY "")
set(BFR_COMPRESSION_LIBS "")
set(BFR_COMPRESSION_DEFS "")
set(BFR_CONFIG_EXTRA_DEPS "")
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    list(APPEND BFR_COMPRESSION_LIBS ZLIB::ZLIB)
    list(APPEND BFR_COMPRESSION_DEFS BFR_HAVE_ZLIB)
    string(APPEND BFR_CONFIG_EXTRA_DEPS "find_dependency(ZLIB)\n")
    string(APPEND BFR_COMPRESSION_SUMMARY " zlib")
endif()
find_package(zstd CONFIG QUIET)
if(TARGET zstd::libzstd_shared)
    list(APPEND BFR_COMPRESSION_LIBS zstd::libzstd_shared)
    string(APPEND BFR_CONFIG_EXTRA_DEPS "find_dependency(zstd CONFIG)\n")
elseif(TARGET zstd::libzstd_static)
    list(APPEND BFR_COMPRESSION_LIBS zstd::libzstd_static)
    string(APPEND BFR_CONFIG_EXTRA_DEPS "find_dependency(zstd CONFIG)\n")
endif()
if(NOT TARGET zstd::libzstd_shared AND NOT TARGET zstd::libzstd_static)
    find_path(ZSTD_INCLUDE_DIR zstd.h)
    find_library(ZSTD_LIBRARY NAMES zstd libzstd zstd_static)
    if(ZSTD_INCLUDE_DIR AND ZSTD_LIBRARY)
        add_library(bfr_zstd INTERFACE)
        target_include_directories(bfr_zstd INTERFACE ${ZSTD_INCLUDE_DIR})
        target_link_libraries(bfr_zstd INTERFACE ${ZSTD_LIBRARY})
        list(APPEND BFR_COMPRESSION_LIBS bfr_zstd)
    endif()
endif()
if(TARGET zstd::libzstd_shared OR TARGET zstd::libzstd_static OR TARGET bfr_zstd)
    list(APPEND BFR_COMPRESSION_DEFS BFR_HAVE_ZSTD)
    string(APPEND BFR_COMPRESSION_SUMMARY " zstd")
endif()
find_path(LZO_INCLUDE_DIR lzo/lzo1x.h)
find_library(LZO_LIBRARY NAMES lzo2 liblzo2)
if(LZO_INCLUDE_DIR AND LZO_LIBRARY)
    add_library(bfr_lzo INTERFACE)
    target_include_directories(bfr_lzo INTERFACE ${LZO_INCLUDE_DIR})
    target_link_libraries(bfr_lzo INTERFACE ${LZO_LIBRARY})
    list(APPEND BFR_COMPRESSION_LIBS bfr_lzo)
    list(APPEND BFR_COMPRESSION_DEFS BFR_HAVE_LZO)
    string(APPEND BFR_COMPRESSION_SUMMARY " lzo")
endif()
if(NOT BFR_COMPRESSION_SUMMARY)
    set(BFR_COMPRESSION_SUMMARY " (none: compressed extents will be reported unreadable)")
endif()
message(STATUS "Recovery decompression support:${BFR_COMPRESSION_SUMMARY}")

# Embedded catalog schema.
set(GEN_DIR "${CMAKE_BINARY_DIR}/generated_include")
set(SCHEMA_SQL "${CMAKE_SOURCE_DIR}/src/core/catalog/schema.sql")

add_custom_command(
    OUTPUT "${GEN_DIR}/generated/schema_embed.h"
    COMMAND ${CMAKE_COMMAND} -DSCHEMA=${SCHEMA_SQL} -DOUT=${GEN_DIR}/generated/schema_embed.h
    -P ${CMAKE_SOURCE_DIR}/cmake/embed_schema.cmake
    DEPENDS "${SCHEMA_SQL}" "${CMAKE_SOURCE_DIR}/cmake/embed_schema.cmake"
    COMMENT "Embedding schema.sql"
    VERBATIM
)

add_custom_target(btrfs_retriever_schema DEPENDS "${GEN_DIR}/generated/schema_embed.h")

# The LICENSE text, compiled into the GUI.
add_custom_command(
    OUTPUT "${GEN_DIR}/generated/license_embed.h"
    COMMAND ${CMAKE_COMMAND} -DLICENSE=${CMAKE_SOURCE_DIR}/LICENSE -DOUT=${GEN_DIR}/generated/license_embed.h
    -P ${CMAKE_SOURCE_DIR}/cmake/embed_license.cmake
    DEPENDS "${CMAKE_SOURCE_DIR}/LICENSE" "${CMAKE_SOURCE_DIR}/cmake/embed_license.cmake"
    COMMENT "Embedding LICENSE"
    VERBATIM
)
add_custom_target(btrfs_retriever_license DEPENDS "${GEN_DIR}/generated/license_embed.h")

# Platform-specific process runner
if(WIN32)
    set(PLATFORM_SOURCES src/lib/win32_process_runner.cpp)
else()
    set(PLATFORM_SOURCES src/lib/posix_process_runner.cpp)
endif()

# File-based record library (manifest, index, extraction, verification).
add_library(bfr_core STATIC
    src/lib/status.cpp 
    src/lib/manifest.cpp 
    src/lib/index.cpp 
    src/lib/extraction.cpp
    src/lib/verify.cpp 
    src/lib/digest.cpp 
    src/lib/run.cpp
    ${PLATFORM_SOURCES}
)

target_include_directories(bfr_core PUBLIC $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}> PRIVATE src)
target_link_libraries(bfr_core PUBLIC OpenSSL::Crypto PRIVATE $<BUILD_INTERFACE:btrfs_retriever_options>)

# Btrfs engine.
add_library(btrfs_retriever_engine STATIC
    src/core/image/image.cpp
    src/core/image/ewf.cpp
    src/core/image/vdi.cpp
    src/core/image/vmdk.cpp
    src/core/image/source.cpp
    src/core/image/identity.cpp
    src/core/metadata/csum.cpp 
    src/core/metadata/superblock.cpp 
    src/core/metadata/chunk_tree.cpp
    src/core/metadata/tree_walk.cpp 
    src/core/metadata/root_tree.cpp 
    src/core/metadata/fs_tree.cpp
    src/core/index/block_index.cpp
    src/core/catalog/catalog_store.cpp 
    src/core/catalog/catalog.cpp
    src/core/scan/scan_options.cpp 
    src/core/scan/scan.cpp
    src/core/scan/root_resolve.cpp
    src/core/scan/scan_commit.cpp
    src/core/scan/audit.cpp
    src/core/recover/confidence.cpp
    src/core/recover/extent.cpp
    src/core/recover/recover.cpp
    src/core/recover/filter.cpp
    src/core/recover/recovery_record.cpp
    src/core/recover/recover_run.cpp
    src/core/recover/run_tools.cpp
)

add_dependencies(btrfs_retriever_engine btrfs_retriever_schema)
target_compile_definitions(btrfs_retriever_engine PUBLIC ${BFR_COMPRESSION_DEFS})
target_link_libraries(btrfs_retriever_engine PUBLIC ${BFR_COMPRESSION_LIBS})
target_include_directories(btrfs_retriever_engine PUBLIC $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/src> PRIVATE "${GEN_DIR}")

# SQLite target name differs across CMake/FindSQLite3 versions.
set(_bfr_sqlite_target "")
if(TARGET SQLite3::SQLite3)
    set(_bfr_sqlite_target SQLite3::SQLite3)
elseif(TARGET SQLite::SQLite3)
    set(_bfr_sqlite_target SQLite::SQLite3)
elseif(TARGET unofficial::sqlite3::sqlite3)
    set(_bfr_sqlite_target unofficial::sqlite3::sqlite3)
endif()
if(NOT _bfr_sqlite_target)
    message(FATAL_ERROR "SQLite3 target not found (expected SQLite3::SQLite3, SQLite::SQLite3 or unofficial::sqlite3::sqlite3)")
endif()
target_link_libraries(btrfs_retriever_engine PUBLIC bfr_core ${_bfr_sqlite_target} PRIVATE $<BUILD_INTERFACE:btrfs_retriever_options>)
# Also expose for tests/exes that may need explicit sqlite on MSVC.
set(BFR_SQLITE_TARGET ${_bfr_sqlite_target} CACHE INTERNAL "")
set(BFR_SQLITE_LIB ${SQLite3_LIBRARY} CACHE INTERNAL "")

# Front-end API shared by the GUI and tests: GuiApi and JobRunner. No Qt here, so
# it builds and is tested everywhere.
add_library(bfr_gui_api STATIC src/lib/gui_api.cpp src/lib/job_runner.cpp)
target_include_directories(bfr_gui_api PUBLIC $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include> $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}> PRIVATE src)
target_link_libraries(bfr_gui_api PUBLIC btrfs_retriever_engine PRIVATE $<BUILD_INTERFACE:btrfs_retriever_options>)
find_package(Threads REQUIRED)
target_link_libraries(bfr_gui_api PUBLIC Threads::Threads)

add_executable(bfr-cli src/cli/main.cpp)
target_compile_definitions(bfr-cli PRIVATE BTRFS_RETRIEVER_CLI_VERSION="${PROJECT_VERSION}")
target_link_libraries(bfr-cli PRIVATE btrfs_retriever_engine btrfs_retriever_options ${BFR_SQLITE_TARGET} ${BFR_SQLITE_LIB})

add_executable(bfr-extract src/apps/bfr_extract.cpp)
target_link_libraries(bfr-extract PRIVATE bfr_core btrfs_retriever_options)

add_executable(bfr-verify src/apps/bfr_verify.cpp)
target_link_libraries(bfr-verify PRIVATE bfr_core btrfs_retriever_options)

# ---------------------------------------------------------------------------
# GUI Target (Qt6)
# ---------------------------------------------------------------------------
if(BTRFS_RETRIEVER_BUILD_GUI)
    set(BFR_QT_COMPONENTS Widgets Core)
    if(BTRFS_RETRIEVER_UPDATE_CHECK)
        list(APPEND BFR_QT_COMPONENTS Network)
    endif()
    find_package(Qt6 REQUIRED COMPONENTS ${BFR_QT_COMPONENTS})
    qt_standard_project_setup()
    # qt_standard_project_setup() turns on AUTOMOC and AUTOUIC but not AUTORCC (Qt docs), so
    # without this the .qrc below is silently ignored and every ":/icons/..." lookup is empty.
    set(CMAKE_AUTORCC ON)

    set(GUI_SOURCES
        src/gui/main.cpp
        src/gui/mainwindow.cpp
        src/gui/job_controller.cpp
        src/gui/widgets/file_browser.cpp
        src/gui/widgets/log_viewer.cpp
        src/gui/widgets/scan_config_dialog.cpp
        src/gui/widgets/recovery_results_dialog.cpp
        src/gui/widgets/about_dialog.cpp
        src/gui/widgets/busy_overlay.cpp
        src/gui/widgets/welcome_page.cpp
        src/gui/theme.cpp
        src/gui/models/manifest_model.cpp
    )

    set(GUI_HEADERS
        src/gui/mainwindow.hpp
        src/gui/job_controller.hpp
        src/gui/widgets/file_browser.hpp
        src/gui/widgets/log_viewer.hpp
        src/gui/widgets/scan_config_dialog.hpp
        src/gui/widgets/recovery_results_dialog.hpp
        src/gui/widgets/about_dialog.hpp
        src/gui/widgets/busy_overlay.hpp
        src/gui/widgets/welcome_page.hpp
        src/gui/theme.hpp
        src/gui/branding.hpp
        src/gui/models/manifest_model.hpp
    )

    qt_add_executable(btrfs-retriever
        MANUAL_FINALIZATION
        ${GUI_SOURCES}
        ${GUI_HEADERS}
        src/gui/resources.qrc
    )

    add_dependencies(btrfs-retriever btrfs_retriever_license)

    target_compile_definitions(btrfs-retriever PRIVATE BTRFS_RETRIEVER_CLI_VERSION="${PROJECT_VERSION}")

    target_link_libraries(btrfs-retriever PRIVATE
        bfr_gui_api
        bfr_core
        btrfs_retriever_engine
        Qt6::Widgets
        Qt6::Core
        btrfs_retriever_options
    )
    if(BTRFS_RETRIEVER_UPDATE_CHECK)
        target_link_libraries(btrfs-retriever PRIVATE Qt6::Network)
        target_compile_definitions(btrfs-retriever PRIVATE BFR_UPDATE_CHECK=1)
    endif()

    target_include_directories(btrfs-retriever PRIVATE include src "${GEN_DIR}")
    if(WIN32)
        set_target_properties(btrfs-retriever PROPERTIES WIN32_EXECUTABLE TRUE)
        target_sources(btrfs-retriever PRIVATE packaging/windows/app.rc)
    elseif(APPLE)
        set(MACOSX_BUNDLE_ICON_FILE app.icns)
        set_source_files_properties(resources/icons/app.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        target_sources(btrfs-retriever PRIVATE resources/icons/app.icns)
        set_target_properties(btrfs-retriever PROPERTIES MACOSX_BUNDLE TRUE)
    endif()
    set_target_properties(btrfs-retriever PROPERTIES AUTORCC ON)
    qt_finalize_executable(btrfs-retriever)
endif()

install(TARGETS bfr-cli bfr-extract bfr-verify RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(BTRFS_RETRIEVER_BUILD_GUI)
    install(TARGETS btrfs-retriever RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if(WIN32)
        # Copies the Qt DLLs and plugins (platforms, styles, imageformats...) next to the
        # installed GUI so the installer's program runs on a machine without Qt.
        qt_generate_deploy_app_script(TARGET btrfs-retriever OUTPUT_SCRIPT BFR_DEPLOY_SCRIPT
                                      NO_UNSUPPORTED_PLATFORM_ERROR)
        install(SCRIPT ${BFR_DEPLOY_SCRIPT})
    endif()
    if(UNIX AND NOT APPLE)
        install(FILES packaging/linux/btrfs-retriever.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
        foreach(_sz 16 24 32 48 64 128 256 512)
            install(FILES resources/icons/hicolor/${_sz}x${_sz}/btrfs-retriever.png
                    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sz}x${_sz}/apps)
        endforeach()
        install(FILES resources/icons/icon.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
                RENAME btrfs-retriever.svg)
    endif()
endif()

# --- Library (C++ API for other programs) ---
# Install with -DBTRFS_RETRIEVER_INSTALL_LIBRARY=ON; consumers use
#   find_package(btrfs-retriever CONFIG REQUIRED)
#   target_link_libraries(app PRIVATE btrfs_retriever::gui_api)
# The supported public headers are include/bfr/*.hpp; src/core is internal.
option(BTRFS_RETRIEVER_INSTALL_LIBRARY "Install the static libraries, headers and CMake package" OFF)
if(BTRFS_RETRIEVER_INSTALL_LIBRARY)
    include(CMakePackageConfigHelpers)
    set(_bfr_exports bfr_core btrfs_retriever_engine bfr_gui_api)
    foreach(_t bfr_zstd bfr_lzo)
        if(TARGET ${_t})
            list(APPEND _bfr_exports ${_t})
        endif()
    endforeach()
    install(TARGETS ${_bfr_exports} EXPORT btrfs_retriever_targets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(DIRECTORY include/bfr DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} FILES_MATCHING PATTERN "*.hpp")
    install(EXPORT btrfs_retriever_targets NAMESPACE btrfs_retriever:: FILE btrfs-retriever-targets.cmake
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/btrfs-retriever)
    configure_package_config_file(cmake/btrfs-retriever-config.cmake.in
            "${CMAKE_BINARY_DIR}/btrfs-retriever-config.cmake"
            INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/btrfs-retriever)
    write_basic_package_version_file("${CMAKE_BINARY_DIR}/btrfs-retriever-config-version.cmake"
            VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_BINARY_DIR}/btrfs-retriever-config.cmake"
                  "${CMAKE_BINARY_DIR}/btrfs-retriever-config-version.cmake"
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/btrfs-retriever)
endif()

# --- Packaging (CPack) ---
set(CPACK_PACKAGE_NAME "btrfs-retriever")
set(CPACK_PACKAGE_VENDOR "Midg.Inc Forensics")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Recover deleted Btrfs files from disk images")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/GreyDrew/btrfs-retriever")
set(CPACK_PACKAGE_CONTACT "Theophelus Chirambiwa, Midg.Inc Forensics")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Btrfs Retriever")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
# Start Menu shortcut for the GUI only; bfr-cli is a console tool and is reached through PATH.
set(CPACK_PACKAGE_EXECUTABLES "btrfs-retriever;Btrfs Retriever")
set(CPACK_STRIP_FILES TRUE)

# Installer icons
set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}/resources/icons/app.ico")
set(CPACK_NSIS_MUI_UNIICON "${CMAKE_SOURCE_DIR}/resources/icons/app.ico")
set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\btrfs-retriever.exe")
set(CPACK_NSIS_DISPLAY_NAME "Btrfs Retriever")
set(CPACK_NSIS_PACKAGE_NAME "Btrfs Retriever")
set(CPACK_NSIS_MUI_WELCOMEFINISHPAGE_BITMAP "${CMAKE_SOURCE_DIR}/resources/installer/welcome.bmp")
set(CPACK_NSIS_MUI_UNWELCOMEFINISHPAGE_BITMAP "${CMAKE_SOURCE_DIR}/resources/installer/welcome.bmp")
set(CPACK_NSIS_WELCOME_TITLE "Welcome to Btrfs Retriever")
set(CPACK_NSIS_FINISH_TITLE "Btrfs Retriever is installed")
set(CPACK_NSIS_BRANDING_TEXT "Btrfs Retriever - Midg.Inc Forensics")
set(CPACK_NSIS_MUI_FINISHPAGE_RUN "btrfs-retriever.exe")
set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/GreyDrew/btrfs-retriever")
set(CPACK_NSIS_HELP_LINK "https://github.com/GreyDrew/btrfs-retriever/issues")
set(CPACK_NSIS_MANIFEST_DPI_AWARE ON)
# PATH page (bfr-cli on the PATH) and a replace-the-old-version check on upgrade. The
# uninstaller removes only what the installer put in place: recovery runs live in the
# user's own folders and are never touched.
set(CPACK_NSIS_MODIFY_PATH ON)
set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
set(CPACK_WIX_PRODUCT_ICON "${CMAKE_SOURCE_DIR}/resources/icons/app.ico")
set(CPACK_WIX_PROGRAM_MENU_FOLDER "Btrfs Retriever")
set(CPACK_WIX_UI_BANNER "${CMAKE_SOURCE_DIR}/resources/installer/banner.bmp")
set(CPACK_WIX_UI_DIALOG "${CMAKE_SOURCE_DIR}/resources/installer/dialog.bmp")
# Fixed for the life of the product: it is how a newer MSI replaces an older one.
set(CPACK_WIX_UPGRADE_GUID "EB46744B-30A1-48AE-85FC-1F4C6B1B956A")

# Linux packages
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Midg.Inc Forensics")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "btrfs-progs")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE "MIT")
set(CPACK_RPM_PACKAGE_GROUP "Applications/System")
set(CPACK_RPM_PACKAGE_SUGGESTS "btrfs-progs")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)

# Default generator by platform (override with -DCPACK_GENERATOR=...)
if(WIN32)
    set(CPACK_GENERATOR "ZIP;NSIS")
    # The MSI needs the WiX Toolset on PATH (candle.exe for WiX 3, wix.exe for WiX 4+).
    find_program(BFR_WIX_CANDLE candle)
    find_program(BFR_WIX_CLI wix)
    if(BFR_WIX_CANDLE OR BFR_WIX_CLI)
        list(APPEND CPACK_GENERATOR WIX)
    endif()
elseif(UNIX AND NOT APPLE)
    set(CPACK_GENERATOR "TGZ;DEB;RPM")
endif()

if(BTRFS_RETRIEVER_NSIS_PER_USER AND (WIN32 OR BFR_NSIS_FORCE))
    include(cmake/BfrNsisPerUser.cmake)
    bfr_nsis_per_user("${CMAKE_BINARY_DIR}/nsis_template")
    if(BFR_NSIS_PER_USER_ACTIVE)
        set(CPACK_NSIS_INSTALL_ROOT "$LOCALAPPDATA\\\\Programs")
    endif()
endif()

include(CPack)

if(BTRFS_RETRIEVER_BUILD_TESTS)
    enable_testing()
    foreach(t test_extraction test_verify test_records)
        add_executable(${t} tests/${t}.cpp)
        target_link_libraries(${t} PRIVATE bfr_core btrfs_retriever_options)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    add_executable(test_scan_options tests/unit/test_scan_options.cpp)
    target_link_libraries(test_scan_options PRIVATE btrfs_retriever_engine btrfs_retriever_options ${BFR_SQLITE_TARGET} ${BFR_SQLITE_LIB})
    add_test(NAME test_scan_options COMMAND test_scan_options)

    add_executable(test_engine tests/test_engine.cpp)
    target_include_directories(test_engine PRIVATE tests)
    target_link_libraries(test_engine PRIVATE btrfs_retriever_engine btrfs_retriever_options ${BFR_SQLITE_TARGET} ${BFR_SQLITE_LIB})
    add_test(NAME test_engine COMMAND test_engine)
    
    add_executable(test_recovery tests/test_recovery.cpp)
    target_include_directories(test_recovery PRIVATE tests)
    target_link_libraries(test_recovery PRIVATE btrfs_retriever_engine btrfs_retriever_options)
    add_test(NAME test_recovery COMMAND test_recovery)
    
    add_executable(test_image_source tests/test_image_source.cpp)
    target_include_directories(test_image_source PRIVATE tests)
    target_link_libraries(test_image_source PRIVATE btrfs_retriever_engine btrfs_retriever_options)
    add_test(NAME test_image_source COMMAND test_image_source)
    
    add_executable(test_vmdk tests/test_vmdk.cpp)
    target_include_directories(test_vmdk PRIVATE tests)
    target_link_libraries(test_vmdk PRIVATE btrfs_retriever_engine btrfs_retriever_options)
    add_test(NAME test_vmdk COMMAND test_vmdk)

    add_executable(test_gui_api tests/test_gui_api.cpp)
    target_include_directories(test_gui_api PRIVATE tests)
    target_link_libraries(test_gui_api PRIVATE bfr_gui_api btrfs_retriever_options)
    add_test(NAME test_gui_api COMMAND test_gui_api)

    add_executable(make_image tests/e2e/make_image.cpp)
    target_include_directories(make_image PRIVATE tests)
    target_link_libraries(make_image PRIVATE btrfs_retriever_engine btrfs_retriever_options)
    
    add_test(NAME cli_e2e
           COMMAND ${CMAKE_COMMAND} -DBIN=$<TARGET_FILE_DIR:bfr-cli> -DEXT=${CMAKE_EXECUTABLE_SUFFIX} -DWORK=${CMAKE_BINARY_DIR}/cli_e2e_work
                   -P ${CMAKE_SOURCE_DIR}/tests/e2e/cli_e2e.cmake)
endif()
