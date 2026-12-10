cmake_minimum_required(VERSION 3.25)
project(TDMDependencies LANGUAGES C CXX)
include(ExternalProject)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
include("${CMAKE_CURRENT_LIST_DIR}/../FetchLocked.cmake")
set(static_dependencies boost openssl)
foreach(name IN ITEMS boost openssl flatbuffers)
  tdm_archive(${name})
endforeach()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # The release ships generated configure and Makefile.in files. Resetting
  # their timestamps makes GNU Make try to regenerate them with Autotools.
  tdm_archive(libusb PRESERVE_TIMESTAMPS)
  list(APPEND static_dependencies libusb)
endif()

foreach(name IN LISTS static_dependencies)
  ExternalProject_Add(build_${name}
    SOURCE_DIR "${${name}_SOURCE_DIR}" DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
    CONFIGURE_COMMAND "" INSTALL_COMMAND "" BUILD_IN_SOURCE TRUE
    BUILD_COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../../scripts/build_dependency.py"
      ${name} --source "${${name}_SOURCE_DIR}" --prefix "${TDM_DEPS_PREFIX}"
      --arch "${TDM_ARCH}" --deployment-target "${TDM_MACOS_MIN}")
endforeach()

set(host_args)
if(APPLE)
  list(APPEND host_args "-DCMAKE_OSX_ARCHITECTURES=${CMAKE_HOST_SYSTEM_PROCESSOR}")
endif()
ExternalProject_Add(build_flatc
  SOURCE_DIR "${flatbuffers_SOURCE_DIR}" DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
  CMAKE_GENERATOR Ninja
  CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release
    -DFLATBUFFERS_BUILD_TESTS=OFF -DFLATBUFFERS_BUILD_FLATLIB=OFF -DFLATBUFFERS_BUILD_FLATHASH=OFF
    -DFLATBUFFERS_BUILD_FLATC=ON -DFLATBUFFERS_INSTALL=ON "-DCMAKE_INSTALL_PREFIX=${TDM_DEPS_PREFIX}/host" ${host_args}
  BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --config Release --target flatc
  INSTALL_COMMAND "${CMAKE_COMMAND}" --install <BINARY_DIR> --config Release)
