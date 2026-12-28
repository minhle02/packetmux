# The async SDK for C++. It links the core directly, not through the C ABI.
find_package(Threads REQUIRED)

add_library(packetmux_sdk STATIC
    src/Async.cpp
    src/Connection.cpp
    src/Errors.cpp
    src/EventLoop.cpp
    src/JsonReader.cpp
    src/Log.cpp
    src/Params.cpp
    src/PeerSession.cpp
    src/RunLoop.cpp
    src/Server.cpp
    src/SessionHost.cpp
    src/Signal.cpp
    src/Stream.cpp
    src/Task.cpp
    src/Transport.cpp
    src/client/Client.cpp
    src/client/ClientStates.cpp
)
add_library(packetmux::sdk ALIAS packetmux_sdk)
target_link_libraries(packetmux_sdk PUBLIC packetmux::packetmux Threads::Threads)

# A memory transport and the transport checks, for consumers' own tests.
add_library(packetmux_sdk_testing STATIC src/Testing.cpp)
add_library(packetmux::sdk_testing ALIAS packetmux_sdk_testing)
target_link_libraries(packetmux_sdk_testing PUBLIC packetmux::sdk)

foreach(TARGET packetmux_sdk packetmux_sdk_testing)
    set_target_properties(${TARGET} PROPERTIES CXX_EXTENSIONS OFF)
    target_include_directories(${TARGET}
        PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    if(MSVC)
        target_compile_options(${TARGET} PRIVATE
            /W4 /permissive- $<$<BOOL:${PACKETMUX_WERROR}>:/WX>)
    else()
        target_compile_options(${TARGET} PRIVATE
            -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
            $<$<BOOL:${PACKETMUX_WERROR}>:-Werror>)
    endif()
endforeach()

if(PACKETMUX_BUILD_TESTS)
    add_subdirectory(tests)
    add_subdirectory(example)
endif()
