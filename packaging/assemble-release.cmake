# Combines the per-platform packages into one download:
#
#   btrfs-retriever-<version>/
#     linux/    .tar.gz .deb .rpm
#     windows/  .zip .exe installer .msi
#     docs/  README.md  LICENSE  Changelog.md
#
# usage: cmake -DLINUX_DIR=<dir> -DWINDOWS_DIR=<dir> -DSOURCE_DIR=<repo> -DVERSION=<x.y.z>
#              -DOUT_DIR=<dir> -P packaging/assemble-release.cmake
foreach(v LINUX_DIR WINDOWS_DIR SOURCE_DIR VERSION OUT_DIR)
  if(NOT ${v})
    message(FATAL_ERROR "pass -D${v}=...")
  endif()
endforeach()
foreach(v LINUX_DIR WINDOWS_DIR SOURCE_DIR OUT_DIR)
  get_filename_component(${v} "${${v}}" ABSOLUTE)
endforeach()
set(ROOT "${OUT_DIR}/btrfs-retriever-${VERSION}")
file(REMOVE_RECURSE "${ROOT}")
file(MAKE_DIRECTORY "${ROOT}/linux" "${ROOT}/windows")
file(GLOB linux_files "${LINUX_DIR}/*.tar.gz" "${LINUX_DIR}/*.deb" "${LINUX_DIR}/*.rpm")
file(GLOB win_files "${WINDOWS_DIR}/*.zip" "${WINDOWS_DIR}/*.exe" "${WINDOWS_DIR}/*.msi")
if(NOT linux_files)
  message(FATAL_ERROR "no Linux packages in ${LINUX_DIR}")
endif()
if(NOT win_files)
  message(FATAL_ERROR "no Windows packages in ${WINDOWS_DIR}")
endif()
file(COPY ${linux_files} DESTINATION "${ROOT}/linux")
file(COPY ${win_files} DESTINATION "${ROOT}/windows")
file(COPY "${SOURCE_DIR}/docs" DESTINATION "${ROOT}")
file(COPY "${SOURCE_DIR}/README.md" "${SOURCE_DIR}/LICENSE" "${SOURCE_DIR}/Changelog.md" DESTINATION "${ROOT}")
execute_process(
  COMMAND ${CMAKE_COMMAND} -E tar cf "btrfs-retriever-${VERSION}-all-platforms.zip" --format=zip "btrfs-retriever-${VERSION}"
  WORKING_DIRECTORY "${OUT_DIR}"
  RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "could not create the archive")
endif()
message(STATUS "wrote ${OUT_DIR}/btrfs-retriever-${VERSION}-all-platforms.zip")
