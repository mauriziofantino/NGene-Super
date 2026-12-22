# Opt-in through CMAKE_PROJECT_NGene_INCLUDE in an isolated Linux profiling build.
function(ngene_add_rx_probe_linux)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "The RX benchmark driver uses Linux process accounting")
    endif()
    add_executable(rx_probe_linux EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/rx_probe_linux.c")
    target_link_libraries(rx_probe_linux PRIVATE ngene_core)
    add_executable(rx_native_probe_linux EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/rx_native_probe_linux.c")
    target_link_libraries(rx_native_probe_linux PRIVATE ngene_core)
endfunction()

cmake_language(DEFER CALL ngene_add_rx_probe_linux)
