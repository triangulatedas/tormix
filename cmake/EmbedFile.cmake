# tormix_embed_file(<input> <symbol> <output.cpp>)
# Turns a binary file into a C++ source with
#   extern const unsigned char <symbol>[];  extern const std::size_t <symbol>_size;
# The output is only rewritten when the content changes (no needless rebuilds).
function(tormix_embed_file input symbol output)
  file(READ "${input}" hex HEX)
  string(LENGTH "${hex}" hexLength)
  math(EXPR size "${hexLength} / 2")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  set(content "// Generated from ${input} - do not edit.\n#include <cstddef>\n\
alignas(4) extern const unsigned char ${symbol}[] = {${bytes}};\n\
extern const std::size_t ${symbol}_size = ${size};\n")
  file(WRITE "${output}.tmp" "${content}")
  configure_file("${output}.tmp" "${output}" COPYONLY)
endfunction()
