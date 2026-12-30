add_executable(packetmux_sdk_tests
    AsyncTest.cpp
    LifetimeTest.cpp
    PushTransportTest.cpp
    SdkConformanceTest.cpp
    StreamTypeTest.cpp
    TcpTransportTest.cpp
    ../example/TcpTransport.cpp
)
target_link_libraries(packetmux_sdk_tests PRIVATE
    packetmux::sdk_testing GTest::gtest_main nlohmann_json::nlohmann_json
    $<$<PLATFORM_ID:Windows>:ws2_32>)
target_compile_definitions(packetmux_sdk_tests PRIVATE
    PACKETMUX_CONFORMANCE_DIR="${PROJECT_SOURCE_DIR}/conformance"
)

include(GoogleTest)
# A task that never wakes hangs its test, so each one has a limit.
gtest_discover_tests(packetmux_sdk_tests PROPERTIES TIMEOUT 60)
