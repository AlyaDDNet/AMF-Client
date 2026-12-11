if(NOT CMAKE_CROSSCOMPILING)
  find_package(PkgConfig QUIET)
  pkg_check_modules(PC_CURL libcurl)
endif()

if(TARGET_OS STREQUAL "linux" AND AMF_BUILD_RELOCATABLE_PORTABLE)
  # Linux portable releases need a real runtime libcurl. The bundled Linux
  # library in the source tree is a link stub, so prefer the system pkg-config
  # paths for both the library and headers in this packaging mode.
  set(HINTS_CURL_LIBDIR ${PC_CURL_LIBDIR} ${PC_CURL_LIBRARY_DIRS})
  set(PATHS_CURL_LIBDIR ${PC_CURL_LIBDIR} ${PC_CURL_LIBRARY_DIRS})
  set(HINTS_CURL_INCLUDEDIR ${PC_CURL_INCLUDE_DIRS})
  set(PATHS_CURL_INCLUDEDIR ${PC_CURL_INCLUDE_DIRS})
else()
  set_extra_dirs_lib(CURL curl)
endif()
find_library(CURL_LIBRARY
  NAMES curl
  HINTS ${HINTS_CURL_LIBDIR} ${PC_CURL_LIBDIR} ${PC_CURL_LIBRARY_DIRS}
  PATHS ${PATHS_CURL_LIBDIR}
  ${CROSSCOMPILING_NO_CMAKE_SYSTEM_PATH}
)
if(NOT (TARGET_OS STREQUAL "linux" AND AMF_BUILD_RELOCATABLE_PORTABLE))
  set_extra_dirs_include(CURL curl "${CURL_LIBRARY}")
endif()
find_path(CURL_INCLUDEDIR curl/curl.h
  HINTS ${HINTS_CURL_INCLUDEDIR} ${PC_CURL_INCLUDE_DIRS}
  PATHS ${PATHS_CURL_INCLUDEDIR}
  ${CROSSCOMPILING_NO_CMAKE_SYSTEM_PATH}
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Curl DEFAULT_MSG CURL_LIBRARY CURL_INCLUDEDIR)

mark_as_advanced(CURL_LIBRARY CURL_INCLUDEDIR)

if(CURL_FOUND)
  is_bundled(CURL_BUNDLED "${CURL_LIBRARY}")
  if(TARGET_OS STREQUAL "linux" AND AMF_BUILD_RELOCATABLE_PORTABLE AND CURL_BUNDLED)
    message(FATAL_ERROR "Linux portable release selected the bundled curl link stub instead of the system runtime library")
  endif()
  set(CURL_LIBRARIES ${CURL_LIBRARY})
  set(CURL_INCLUDE_DIRS ${CURL_INCLUDEDIR})
  if (CURL_BUNDLED AND TARGET_OS STREQUAL "windows" AND TARGET_CPU_ARCHITECTURE STREQUAL "arm64")
    set(CURL_COPY_FILES
      "${EXTRA_CURL_LIBDIR}/libcurl-4.dll"
    )
  elseif(CURL_BUNDLED AND TARGET_OS STREQUAL "windows")
    set(CURL_COPY_FILES
      "${EXTRA_CURL_LIBDIR}/libcurl.dll"
      "${EXTRA_CURL_LIBDIR}/zlib1.dll"
    )
  else()
    set(CURL_COPY_FILES)
  endif()
endif()
