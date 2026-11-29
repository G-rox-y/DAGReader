file(READ "${SPV_FILE}" file_bytes HEX)

string(LENGTH "${file_bytes}" hex_len)
math(EXPR byte_count "${hex_len} / 2")

set(array_content "")
set(i 0)
while(i LESS byte_count)
    math(EXPR pos1 "${i} * 2")
    string(SUBSTRING "${file_bytes}" ${pos1} 2 b1)

    math(EXPR pos2 "${i} + 1")
    if(pos2 LESS byte_count)
        math(EXPR pos2hex "${pos2} * 2")
        string(SUBSTRING "${file_bytes}" ${pos2hex} 2 b2)
    else()
        set(b2 "00")
    endif()

    math(EXPR pos3 "${i} + 2")
    if(pos3 LESS byte_count)
        math(EXPR pos3hex "${pos3} * 2")
        string(SUBSTRING "${file_bytes}" ${pos3hex} 2 b3)
    else()
        set(b3 "00")
    endif()

    math(EXPR pos4 "${i} + 3")
    if(pos4 LESS byte_count)
        math(EXPR pos4hex "${pos4} * 2")
        string(SUBSTRING "${file_bytes}" ${pos4hex} 2 b4)
    else()
        set(b4 "00")
    endif()

    set(array_content "${array_content}0x${b4}${b3}${b2}${b1}, ")

    math(EXPR i "${i} + 4")
endwhile()

string(LENGTH "${array_content}" content_len)
if(content_len GREATER 2)
    math(EXPR trim_len "${content_len} - 2")
    string(SUBSTRING "${array_content}" 0 ${trim_len} array_content)
endif()

file(WRITE "${OUTPUT_HPP}"
"#pragma once
#include <cstdint>
#include <cstddef>

namespace embedded_shaders {
extern const uint32_t ${NAME}[];
extern const std::size_t ${NAME}_size;
}
")

file(WRITE "${OUTPUT_CPP}"
"#include \"${NAME}.hpp\"

namespace embedded_shaders {
const uint32_t ${NAME}[] = { ${array_content} };
const std::size_t ${NAME}_size = ${byte_count};
}
")
