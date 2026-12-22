set(CMAKE_CXX_STANDARD 17)

add_executable(tst_thymio-device-manager
    runner.cpp
    aesl.cpp
    discovery.cpp
    handshake.cpp
    log.cpp
    property.cpp
    variable_reads.cpp
)
target_link_libraries(tst_thymio-device-manager PUBLIC catch2 thymio-device-manager-lib)
add_test(NAME tst_thymio-device-manager COMMAND tst_thymio-device-manager)

if(WIN32)
  target_sources(tst_thymio-device-manager PRIVATE windows_discovery.cpp)
endif()
