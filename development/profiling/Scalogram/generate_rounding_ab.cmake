# Compile the production PSD with a single intercept at its Q14 FFT call.
if(NOT DEFINED OUTPUT)
    message(FATAL_ERROR "Pass -DOUTPUT=<generated C file>")
endif()
file(WRITE "${OUTPUT}"
    "#include \"ngene/dsp/fft.h\"\n"
    "static int NgPsdAbKernel(const TNgFftPlan *, size_t, const int16_t *, int16_t *, TNgError *);\n"
    "#define NgFftExecuteRounded NgPsdAbKernel\n"
    "#include \"${CMAKE_CURRENT_LIST_DIR}/../../../src/monitoring/analysis.c\"\n"
    "#undef NgFftExecuteRounded\n"
    "#include \"${CMAKE_CURRENT_LIST_DIR}/psd_rounding_ab.inc\"\n")
