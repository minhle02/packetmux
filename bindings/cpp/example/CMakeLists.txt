foreach(EXAMPLE Client Server)
    string(TOLOWER ${EXAMPLE} NAME)
    add_executable(packetmux_example_${NAME} ${EXAMPLE}.cpp TcpTransport.cpp)
    target_link_libraries(packetmux_example_${NAME} PRIVATE
        packetmux::sdk $<$<PLATFORM_ID:Windows>:ws2_32>)
endforeach()
