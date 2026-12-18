# Generate a separate translation unit with access to the private DSP callback.
if(NOT DEFINED OUTPUT)
    message(FATAL_ERROR "Pass -DOUTPUT=<generated C file>")
endif()
file(WRITE "${OUTPUT}"
    "#include \"${CMAKE_CURRENT_LIST_DIR}/../../../src/monitoring/analysis.c\"\n"
    "#include \"${CMAKE_CURRENT_LIST_DIR}/diagnostic_budget.inc\"\n")
