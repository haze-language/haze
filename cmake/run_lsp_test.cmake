if(NOT DEFINED HZ OR NOT DEFINED FIXTURE_DIR OR NOT DEFINED REQUEST_FILE OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "HZ, FIXTURE_DIR, REQUEST_FILE, and OUTPUT are required")
endif()

file(READ "${FIXTURE_DIR}/main.hz" source)
set(text "${source}fn probe() { seq::range }\n")
string(APPEND text "fn listprobe() {\n")
string(APPEND text "    var x = [1, 2, 3]\n")
string(APPEND text "    x.get(1)\n")
string(APPEND text "}\n")
string(REPLACE "\\" "\\\\" text_json "${text}")
string(REPLACE "\"" "\\\"" text_json "${text_json}")
string(REPLACE "\n" "\\n" text_json "${text_json}")
string(REPLACE "\r" "\\r" text_json "${text_json}")

set(bad_text "fn main() {\n    var y i32 = true\n}\n")
set(bad_fixed "fn main() {\n    var y i32 = 1\n}\n")
string(REPLACE "\\" "\\\\" bad_json "${bad_text}")
string(REPLACE "\"" "\\\"" bad_json "${bad_json}")
string(REPLACE "\n" "\\n" bad_json "${bad_json}")
string(REPLACE "\\" "\\\\" fixed_json "${bad_fixed}")
string(REPLACE "\"" "\\\"" fixed_json "${fixed_json}")
string(REPLACE "\n" "\\n" fixed_json "${fixed_json}")

file(TO_CMAKE_PATH "${FIXTURE_DIR}/main.hz" main_path)
file(TO_CMAKE_PATH "${FIXTURE_DIR}/bad.hz" bad_path)
set(main_uri "file://${main_path}")
set(bad_uri "file://${bad_path}")

set(messages "")

macro(add_frame json)
    string(LENGTH "${json}" length)
    string(APPEND messages "Content-Length: ${length}\r\n\r\n${json}")
endmacro()

add_frame("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"rootUri\":\"file://${FIXTURE_DIR}\",\"capabilities\":{}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\",\"languageId\":\"haze\",\"version\":1,\"text\":\"${text_json}\"}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${bad_uri}\",\"languageId\":\"haze\",\"version\":1,\"text\":\"${bad_json}\"}}}")

add_frame("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"textDocument/completion\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":9,\"character\":18}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"textDocument/completion\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":2,\"character\":27}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"textDocument/signatureHelp\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":6,\"character\":19}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/signatureHelp\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":7,\"character\":17}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":7,\"character\":12}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"textDocument/definition\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":6,\"character\":15}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"textDocument/completion\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":9,\"character\":20}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"textDocument/completion\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":12,\"character\":6}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":11,\"character\":9}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":2,\"character\":13}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":2,\"character\":19}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":\"${bad_uri}\",\"version\":2},\"contentChanges\":[{\"text\":\"${fixed_json}\"}]}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":13,\"method\":\"shutdown\",\"params\":null}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"exit\",\"params\":null}")

file(WRITE "${REQUEST_FILE}" "${messages}")

execute_process(
    COMMAND "${HZ}" lsp
    INPUT_FILE "${REQUEST_FILE}"
    OUTPUT_FILE "${OUTPUT}"
    RESULT_VARIABLE result
    ERROR_VARIABLE error
    TIMEOUT 20)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "hz lsp failed: ${error}")
endif()

file(READ "${OUTPUT}" response)

foreach(needle
        "\"completionProvider\""
        "\"signatureHelpProvider\""
        "\"hoverProvider\":true"
        "\"definitionProvider\":true"
        "\"detail\":\"fn range(a i32, b i32) List[i32]\""
        "\"label\":\"left\""
        "\"label\":\"right\""
        "\"signatures\""
        "\"activeParameter\":0"
        "fn helper(p Pair) i32"
        "seq.hz"
        "\"label\":\"get\""
        "fn get(index i32) Option[i32]"
        "\"label\":\"len\""
        "\"value\":\"```haze\\nx List[i32]\\n\\nSize: 8 bytes\\n```\""
        "\"value\":\"```haze\\ntype Pair {"
        "Size: 16 bytes"
        "Size: 4 bytes"
        "\"method\":\"textDocument/publishDiagnostics\""
        "cannot initialise i32 with bool"
        "file://${bad_path}\",\"diagnostics\":[]")
    string(FIND "${response}" "${needle}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "LSP response did not contain ${needle}\n${response}")
    endif()
endforeach()
