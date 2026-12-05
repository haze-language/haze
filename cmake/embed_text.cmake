# Generate a C++ source file containing a text file as a raw string literal.
# Invoked from CMakeLists.txt as a build-time script.

if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "embed_text.cmake requires INPUT and OUTPUT")
endif()

file(READ "${INPUT}" content)
string(LENGTH "${content}" content_size)

set(delimiter "HLR")
set(searching 1)
while(searching)
    set(end_token ")${delimiter}\"")
    string(FIND "${content}" "${end_token}" found)
    if(found EQUAL -1)
        set(searching 0)
    else()
        string(APPEND delimiter "_")
        string(LENGTH "${delimiter}" delimiter_size)
        if(delimiter_size GREATER 16)
            message(FATAL_ERROR "could not find a raw string delimiter for ${INPUT}")
        endif()
    endif()
endwhile()

file(WRITE "${OUTPUT}" "extern \"C\" const char haze_embedded_hlr[] = R\"${delimiter}(")
file(APPEND "${OUTPUT}" "${content}")
file(APPEND "${OUTPUT}" ")${delimiter}\";\n")
file(APPEND "${OUTPUT}"
    "extern \"C\" const unsigned long long haze_embedded_hlr_size = ${content_size}ull;\n")
