include(cmake/CPM.cmake)

function(neoagent_setup_dependencies)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "" FORCE)

  if(NOT TARGET fmt::fmt)
    cpmaddpackage(
      NAME fmt
      GITHUB_REPOSITORY "fmtlib/fmt"
      GIT_TAG "11.1.4"
      GIT_SHALLOW TRUE
      SYSTEM YES
      OPTIONS
        "FMT_TEST OFF"
        "FMT_DOC OFF"
        "FMT_INSTALL OFF"
    )
  endif()

  if(NOT TARGET spdlog::spdlog)
    cpmaddpackage(
      NAME spdlog
      GITHUB_REPOSITORY "gabime/spdlog"
      GIT_TAG "v1.15.2"
      GIT_SHALLOW TRUE
      SYSTEM YES
      OPTIONS
        "SPDLOG_FMT_EXTERNAL ON"
        "SPDLOG_BUILD_TESTS OFF"
        "SPDLOG_BUILD_EXAMPLE OFF"
        "SPDLOG_INSTALL OFF"
    )
  endif()

  if(NOT TARGET nlohmann_json::nlohmann_json)
    cpmaddpackage(
      NAME nlohmann_json
      VERSION 3.11.3
      URL "https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz"
      SYSTEM YES
      OPTIONS
        "JSON_BuildTests OFF"
        "JSON_Install OFF"
    )
  endif()

  if(NOT TARGET CLI11::CLI11)
    cpmaddpackage(
      NAME CLI11
      GITHUB_REPOSITORY "CLIUtils/CLI11"
      GIT_TAG "v2.5.0"
      GIT_SHALLOW TRUE
      SYSTEM YES
      OPTIONS
        "CLI11_BUILD_TESTS OFF"
        "CLI11_BUILD_EXAMPLES OFF"
    )
  endif()

  if(BUILD_TESTING AND NOT TARGET Catch2::Catch2WithMain)
    cpmaddpackage(
      NAME Catch2
      GITHUB_REPOSITORY "catchorg/Catch2"
      GIT_TAG "v3.8.1"
      GIT_SHALLOW TRUE
      SYSTEM YES
      OPTIONS
        "CATCH_INSTALL_DOCS OFF"
        "CATCH_INSTALL_EXTRAS OFF"
    )
  endif()

  # OpenSSL (static): prefer preinstalled static libssl/libcrypto, fallback to CPM openssl-cmake
  set(OPENSSL_USE_STATIC_LIBS TRUE CACHE BOOL "" FORCE)
  if(WIN32 AND NOT MSVC AND EXISTS "D:/Strawberry/c/lib/libssl.a")
    set(OPENSSL_ROOT_DIR "D:/Strawberry/c" CACHE PATH "" FORCE)
  endif()
  find_package(OpenSSL QUIET)
  if(NOT OpenSSL_FOUND)
    message(STATUS "[NeoAgent] System static OpenSSL not found; fetching openssl-cmake via CPM...")
    cpmaddpackage(
      NAME openssl-cmake
      GITHUB_REPOSITORY "jimmy-park/openssl-cmake"
      GIT_TAG "main"
      GIT_SHALLOW TRUE
      OPTIONS
        "OPENSSL_USE_STATIC_LIBS ON"
    )
  endif()

  # Static libcurl via CPM (OpenSSL backend, HTTP/HTTPS only)
  set(BUILD_TESTING_SAVED ${BUILD_TESTING})
  set(BUILD_TESTING OFF)
  set(CURL_STATICLIB ON CACHE BOOL "" FORCE)
  if(WIN32)
    set(CURL_CA_BUNDLE "none" CACHE STRING "" FORCE)
    set(CURL_CA_PATH "none" CACHE STRING "" FORCE)
  endif()
  cpmaddpackage(
    NAME curl
    VERSION 8.11.1
    URL "https://github.com/curl/curl/releases/download/curl-8_11_1/curl-8.11.1.tar.xz"
    SYSTEM YES
    OPTIONS
      "BUILD_SHARED_LIBS OFF"
      "BUILD_STATIC_LIBS ON"
      "BUILD_CURL_EXE OFF"
      "BUILD_LIBCURL_DOCS OFF"
      "BUILD_MISC_DOCS OFF"
      "ENABLE_CURL_MANUAL OFF"
      "HTTP_ONLY ON"
      "CURL_USE_OPENSSL ON"
      "CURL_USE_SCHANNEL OFF"
      "CURL_USE_LIBPSL OFF"
      "CURL_USE_LIBSSH2 OFF"
      "CURL_USE_GSSAPI OFF"
      "USE_LIBIDN2 OFF"
      "CURL_BROTLI OFF"
      "CURL_ZSTD OFF"
      "CURL_ZLIB OFF"
      "ENABLE_ARES OFF"
      "USE_NGHTTP2 OFF"
      "CURL_DISABLE_LDAP ON"
      "CURL_DISABLE_LDAPS ON"
      "CURL_DISABLE_INSTALL ON"
      "CURL_ENABLE_EXPORT_TARGET OFF"
  )
  set(BUILD_TESTING ${BUILD_TESTING_SAVED})

  # Static RTXUI via CPM
  if(EXISTS "${CMAKE_BINARY_DIR}/_deps/rtxui-src/CMakeLists.txt")
    set(CPM_rtxui_SOURCE "${CMAKE_BINARY_DIR}/_deps/rtxui-src" CACHE PATH "" FORCE)
  endif()
  cpmaddpackage(
    NAME rtxui
    GITHUB_REPOSITORY "ArthurSonzogni/RTXUI"
    GIT_TAG "main"
    GIT_SHALLOW TRUE
    SYSTEM YES
    OPTIONS
      "RTXUI_BUILD_TESTS OFF"
      "RTXUI_BUILD_EXAMPLES OFF"
      "RTXUI_BUILD_BENCHMARKS OFF"
      "RTXUI_BUILD_FUZZERS OFF"
      "RTXUI_BUILD_MODULE OFF"
  )
endfunction()
