add_executable(neoagent_tests neoagent_tests.cpp)

target_link_libraries(neoagent_tests
  PRIVATE
    neoagent_core
    Catch2::Catch2WithMain
)

if(NEOAGENT_STATIC_LINK)
  if(MINGW)
    target_link_options(neoagent_tests PRIVATE -static -static-libgcc -static-libstdc++)
  elseif(UNIX AND NOT APPLE)
    target_link_options(neoagent_tests PRIVATE -static-libgcc -static-libstdc++)
    if(NEOAGENT_FULL_STATIC)
      target_link_options(neoagent_tests PRIVATE -static)
    endif()
  endif()
endif()

add_test(NAME neoagent_unit_tests COMMAND neoagent_tests)
add_test(NAME neoagent_cli_version COMMAND $<TARGET_FILE:neoagent> --version)
set_tests_properties(neoagent_cli_version PROPERTIES PASS_REGULAR_EXPRESSION "neoagent 0.1.0")
