# Fails the build when a public C header declares something that tools/c_api/c_api.luwon doesn't.
#
#   cmake -P tools/c_api/check.cmake
#
# This script can't read c_api.luwon, and the build can't run seal. The generator therefore records the code of the
# headers it writes in generated.txt, by running this script with `-DRECORD=<headers>`, and the check compares the
# headers with that record. Comments and the amount of whitespace don't count as code.
cmake_minimum_required(VERSION 3.10)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(MANIFEST "${CMAKE_CURRENT_LIST_DIR}/c_api.luwon")
set(GENERATED "${CMAKE_CURRENT_LIST_DIR}/generated.txt")
set(HEADER_MARK "== ")

# The C++ header of the code generator declares two functions with the export macro, and embedders in C can't use them
set(IGNORED_HEADERS "CodeGen/include/Luau/CodeGen.h")

# Control characters stand in for the characters that mean something in a CMake list
string(ASCII 1 SEMICOLON)
string(ASCII 2 OPEN_BRACKET)
string(ASCII 3 CLOSE_BRACKET)
string(ASCII 4 BACKSLASH)

function(escape text out)
    string(REPLACE "\r" "" text "${text}")
    string(REPLACE "\\" "${BACKSLASH}" text "${text}")
    string(REPLACE ";" "${SEMICOLON}" text "${text}")
    string(REPLACE "[" "${OPEN_BRACKET}" text "${text}")
    string(REPLACE "]" "${CLOSE_BRACKET}" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

function(unescape text out)
    string(REPLACE "${BACKSLASH}" "\\" text "${text}")
    string(REPLACE "${SEMICOLON}" ";" text "${text}")
    string(REPLACE "${OPEN_BRACKET}" "[" text "${text}")
    string(REPLACE "${CLOSE_BRACKET}" "]" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# Gives the escaped text without its comments
function(strip_comments text out)
    set(code "")
    while(TRUE)
        string(FIND "${text}" "//" line_comment)
        string(FIND "${text}" "/*" block_comment)
        if(line_comment EQUAL -1 AND block_comment EQUAL -1)
            break()
        endif()

        if(block_comment EQUAL -1 OR (NOT line_comment EQUAL -1 AND line_comment LESS block_comment))
            set(start ${line_comment})
            set(end_mark "\n")
            set(end_length 0) # the line break stays
        else()
            set(start ${block_comment})
            set(end_mark "*/")
            set(end_length 2)
        endif()

        string(SUBSTRING "${text}" 0 ${start} before)
        string(APPEND code "${before} ")
        string(SUBSTRING "${text}" ${start} -1 text)
        string(FIND "${text}" "${end_mark}" end)
        if(end EQUAL -1)
            set(text "")
            break()
        endif()
        math(EXPR end "${end} + ${end_length}")
        string(SUBSTRING "${text}" ${end} -1 text)
    endwhile()
    set(${out} "${code}${text}" PARENT_SCOPE)
endfunction()

# Gives the lines of the header that hold code, escaped
function(read_code path out)
    file(READ "${path}" text)
    escape("${text}" text)
    strip_comments("${text}" text)
    string(REGEX REPLACE "[ \t]+" " " text "${text}")
    string(REPLACE "\n" ";" text "${text}")

    set(code "")
    foreach(line IN LISTS text)
        string(STRIP "${line}" line)
        if(NOT line STREQUAL "")
            list(APPEND code "${line}")
        endif()
    endforeach()
    set(${out} "${code}" PARENT_SCOPE)
endfunction()

function(hash_manifest out)
    file(READ "${MANIFEST}" text)
    string(REPLACE "\r" "" text "${text}")
    string(SHA256 hash "${text}")
    set(${out} "${hash}" PARENT_SCOPE)
endfunction()

function(record headers)
    hash_manifest(hash)
    set(text "# The code of the headers tools/c_api/main.luwu wrote. The build compares the headers with this file.\n")
    string(APPEND text "c_api.luwon ${hash}\n")
    foreach(header IN LISTS headers)
        read_code("${ROOT}/${header}" code)
        string(REPLACE ";" "\n" code "${code}")
        unescape("${code}" code)
        string(APPEND text "${HEADER_MARK}${header}\n${code}\n")
    endforeach()
    file(WRITE "${GENERATED}" "${text}")
endfunction()

# Raises the error `problem` and lists `lines` under it
function(fail problem lines)
    set(text "")
    foreach(line IN LISTS lines)
        unescape("${line}" line)
        string(APPEND text "\n    ${line}")
    endforeach()
    # CMake prints indented lines as they are and wraps the others
    message(FATAL_ERROR
        "\n  ${problem}${text}\n"
        "  Add or change the API in tools/c_api/c_api.luwon, then run: seal tools/c_api/main.luwu\n")
endfunction()

# Gives the items of `list` that `other` doesn't have
function(subtract list other out)
    set(rest "")
    foreach(item IN LISTS list)
        if(NOT item IN_LIST other)
            list(APPEND rest "${item}")
        endif()
    endforeach()
    set(${out} "${rest}" PARENT_SCOPE)
endfunction()

function(check_header header recorded)
    if(NOT EXISTS "${ROOT}/${header}")
        fail("${header} is missing, and tools/c_api/c_api.luwon declares APIs in it." "")
    endif()

    read_code("${ROOT}/${header}" code)
    if(code STREQUAL recorded)
        return()
    endif()

    subtract("${code}" "${recorded}" added)
    if(added)
        fail("${header} has code that tools/c_api/c_api.luwon doesn't declare:" "${added}")
    endif()
    subtract("${recorded}" "${code}" missing)
    if(missing)
        fail("${header} is missing code that tools/c_api/c_api.luwon declares:" "${missing}")
    endif()
    fail("${header} repeats lines or has them in another order than tools/c_api/c_api.luwon." "")
endfunction()

# Fails when a public header the generator doesn't write declares a C API
function(check_other_headers generated_headers)
    file(GLOB include_dirs "${ROOT}/*/include")
    foreach(dir IN LISTS include_dirs)
        file(GLOB_RECURSE headers RELATIVE "${ROOT}" "${dir}/*.h")
        foreach(header IN LISTS headers)
            if(header IN_LIST generated_headers OR header IN_LIST IGNORED_HEADERS)
                continue()
            endif()

            file(READ "${ROOT}/${header}" text)
            if(NOT text MATCHES "LU[A-Z0-9_]*_API")
                continue()
            endif()

            read_code("${ROOT}/${header}" code)
            # a preprocessor line can name an export macro without declaring anything
            list(FILTER code EXCLUDE REGEX "^#")
            string(REPLACE ";" " " code "${code}")
            string(REGEX MATCHALL "LU[A-Z0-9_]*_API [^${SEMICOLON}(]*\\([^${SEMICOLON}]*" declared "${code}")
            if(declared)
                fail("${header} declares a public C API that tools/c_api/c_api.luwon doesn't:" "${declared}")
            endif()
        endforeach()
    endforeach()
endfunction()

function(check)
    file(READ "${GENERATED}" text)
    escape("${text}" text)
    string(REPLACE "\n" ";" text "${text}")

    set(headers "")
    foreach(line IN LISTS text)
        if(line MATCHES "^${HEADER_MARK}(.*)$")
            set(header "${CMAKE_MATCH_1}")
            list(APPEND headers "${header}")
            set("code_${header}" "")
        elseif(headers AND NOT line STREQUAL "")
            list(APPEND "code_${header}" "${line}")
        elseif(line MATCHES "^c_api.luwon (.*)$")
            set(recorded_hash "${CMAKE_MATCH_1}")
        endif()
    endforeach()

    foreach(header IN LISTS headers)
        check_header("${header}" "${code_${header}}")
    endforeach()
    check_other_headers("${headers}")

    hash_manifest(hash)
    if(NOT hash STREQUAL recorded_hash)
        message(FATAL_ERROR
            "\n  tools/c_api/c_api.luwon changed after the headers were generated.\n"
            "  Run: seal tools/c_api/main.luwu\n")
    endif()
endfunction()

if(RECORD)
    record("${RECORD}")
else()
    check()
endif()
