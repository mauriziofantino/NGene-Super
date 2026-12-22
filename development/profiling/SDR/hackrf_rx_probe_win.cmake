# Opt-in through CMAKE_PROJECT_NGene_INCLUDE in a dedicated profiling build directory.
if(NOT WIN32)
    message(FATAL_ERROR "The HackRF RX thread probe uses Windows thread counters")
endif()

function(ngene_add_hackrf_rx_probe_win)
    if(NOT NGENE_WITH_HACKRF AND NOT NGENE_WITH_RTLSDR)
        message(FATAL_ERROR "The RX thread probe requires HackRF or RTL-SDR")
    endif()
    add_executable(hackrf_rx_probe_win EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hackrf_rx_probe_win.c")
    target_include_directories(hackrf_rx_probe_win PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_link_libraries(hackrf_rx_probe_win PRIVATE ngene_core)
    add_dependencies(hackrf_rx_probe_win ngene)
endfunction()

cmake_language(DEFER CALL ngene_add_hackrf_rx_probe_win)
