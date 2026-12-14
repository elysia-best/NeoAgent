set(NEOAGENT_CORE_SOURCES
  net/http_client.cpp
  net/sse_parser.cpp
  config/settings.cpp
  core/permissions.cpp
  core/goal.cpp
  core/plan_mode.cpp
  core/session_storage.cpp
  core/query_engine.cpp
  providers/anthropic_provider.cpp
  providers/openai_provider.cpp
  tools/tool_registry.cpp
  tools/file_tools.cpp
  tools/shell_tool.cpp
  tools/workflow_tools.cpp
  tools/web_tools.cpp
  acp/acp_server.cpp
  tui/completer.cpp
)

if(WIN32)
  list(APPEND NEOAGENT_CORE_SOURCES
    sandbox/windows/win32_sandbox.cpp
  )
else()
  list(APPEND NEOAGENT_CORE_SOURCES
    sandbox/linux/bpf_helper.c
    sandbox/linux/landlock.cpp
    sandbox/linux/sanitizer.cpp
    sandbox/linux/linux_sandbox.cpp
  )
endif()

add_library(neoagent_core STATIC ${NEOAGENT_CORE_SOURCES})

target_include_directories(neoagent_core
  PUBLIC
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_BINARY_DIR}/configured_files/include"
)

target_compile_definitions(neoagent_core PUBLIC CURL_STATICLIB)

target_link_libraries(neoagent_core
  PUBLIC
    CURL::libcurl_static
    OpenSSL::SSL
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
    fmt::fmt
    spdlog::spdlog
)

if(WIN32)
  target_link_libraries(neoagent_core PUBLIC ws2_32 crypt32 advapi32 userenv bcrypt)
endif()

add_executable(neoagent
  main.cpp
  tui/tui_app.cpp
)

target_link_libraries(neoagent
  PRIVATE
    neoagent_core
    rtxui::rtxui
    CLI11::CLI11
)

if(NEOAGENT_STATIC_LINK)
  if(MINGW)
    target_link_options(neoagent PRIVATE -static -static-libgcc -static-libstdc++)
  elseif(UNIX AND NOT APPLE)
    target_link_options(neoagent PRIVATE -static-libgcc -static-libstdc++)
    if(NEOAGENT_FULL_STATIC)
      target_link_options(neoagent PRIVATE -static)
    endif()
  endif()
endif()
