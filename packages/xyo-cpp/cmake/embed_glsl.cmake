# Generate a C++ raw string literal from a GLSL source file so the GL compute
# path and the Vulkan SPIR-V path share one shader implementation.
file(READ "${SRC}" content)
file(WRITE "${DST}" "R\"XYOGLSL(${content})XYOGLSL\"\n")
