# Generate the shared radix-4 continuation from the production source for the offline lab.
if(NOT DEFINED OUTPUT)
    message(FATAL_ERROR "Pass -DOUTPUT=<generated C file>")
endif()
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../../src/common/dsp/search.c" source)
function(extract begin end output)
    string(FIND "${source}" "${begin}" first)
    string(FIND "${source}" "${end}" last)
    if(first LESS 0 OR last LESS_EQUAL first)
        message(FATAL_ERROR "Cannot extract the current search FFT from search.c")
    endif()
    math(EXPR length "${last} - ${first}")
    string(SUBSTRING "${source}" ${first} ${length} block)
    set("${output}" "${block}" PARENT_SCOPE)
endfunction()
extract("struct TNgSearchFft {" "/** Half-width of the first twiddled" plan)
extract("static TNgComplex Quarter(" "/** Iterative radix-2^2" quarter)
extract("    for (half *= 4; half < size; half *= 4)" "/** Recurrent carrier" tail)
file(WRITE "${OUTPUT}" "/** Offline lab continuation generated from src/common/dsp/search.c. */\n"
    "#include \"ngene/dsp/search.h\"\n#include \"ngene/dsp/fft.h\"\n"
    "#include \"dsp/sample_backend.h\"\n"
    "#if NG_SSE2\n#define NG_SEARCH_SSE 1\n#elif NG_NEON\n#define NG_SEARCH_NEON 1\n#endif\n"
    "${plan}${quarter}"
    "/** Finish the shared FFT after the lab has completed the first radix-4 group. */\n"
    "void NgLabFftTail(const TNgSearchFft *plan, TNgComplex *values, int inverse)\n{\n"
    "    size_t size = plan->size, k, base, half = 1;\n"
    "    const float *table = plan->pairs;\n"
    "${tail}")
