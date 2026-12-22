if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "StripShaderVersion requires INPUT and OUTPUT")
endif()
file(READ "${INPUT}" content)
# The combined parity shader supplies the single #version directive. Include
# copies retain every other line so the original motion/residual implementations
# remain the source of truth.
string(REPLACE "#version 450\r\n" "" content "${content}")
string(REPLACE "#version 450\n" "" content "${content}")
file(WRITE "${OUTPUT}" "${content}")
