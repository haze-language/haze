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

file(READ "${FIXTURE_DIR}/features.hz" features_source)
string(REPLACE "\\" "\\\\" features_json "${features_source}")
string(REPLACE "\"" "\\\"" features_json "${features_json}")
string(REPLACE "\n" "\\n" features_json "${features_json}")
string(REPLACE "\r" "\\r" features_json "${features_json}")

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
file(TO_CMAKE_PATH "${FIXTURE_DIR}/features.hz" features_path)
set(main_uri "file://${main_path}")
set(bad_uri "file://${bad_path}")
set(features_uri "file://${features_path}")

set(messages "")

macro(add_frame json)
    string(LENGTH "${json}" length)
    string(APPEND messages "Content-Length: ${length}\r\n\r\n${json}")
endmacro()

add_frame("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"rootUri\":\"file://${FIXTURE_DIR}\",\"capabilities\":{}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\",\"languageId\":\"haze\",\"version\":1,\"text\":\"${text_json}\"}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${bad_uri}\",\"languageId\":\"haze\",\"version\":1,\"text\":\"${bad_json}\"}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\",\"languageId\":\"haze\",\"version\":1,\"text\":\"${features_json}\"}}}")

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
add_frame("{\"jsonrpc\":\"2.0\",\"id\":20,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":0,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":21,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":9,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":22,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":13,\"character\":22}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":23,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":20,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":24,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":20,\"character\":10}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":25,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":24,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":26,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":25,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":27,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":15,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":28,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":27,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":29,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":29,\"character\":7}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":30,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":32,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":31,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":33,\"character\":8}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":32,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":36,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":33,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":39,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":34,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":1,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":35,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":4,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":36,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":10,\"character\":8}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":37,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":21,\"character\":8}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":38,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":45,\"character\":4}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":39,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":46,\"character\":17}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":40,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":47,\"character\":8}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":43,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":44,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":44,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${main_uri}\"},\"position\":{\"line\":0,\"character\":0}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":45,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":34,\"character\":25}}}")
add_frame("{\"jsonrpc\":\"2.0\",\"id\":46,\"method\":\"textDocument/hover\",\"params\":{\"textDocument\":{\"uri\":\"${features_uri}\"},\"position\":{\"line\":47,\"character\":15}}}")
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
    message(FATAL_ERROR "haze lsp failed: ${error}")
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
        "file://${bad_path}\",\"diagnostics\":[]"
        "**contract**"
        "contract NonNegative(n i32)"
        "**trait**"
        "trait Sized"
        "**type invariant**"
        ": invariant self >= 0"
        "**impl block**"
        "impl Pair of Sized"
        "**function**"
        "fn main() void"
        "**local binding**"
        "var p Pair"
        "**type**"
        "type Pair"
        "**if expression**"
        "Condition type: `bool`"
        "**else branch**"
        "**match expression**"
        "Matched type: `Option[i32]`"
        "**match pattern**"
        "**for range loop**"
        "**for-in loop**"
        "**trait method**"
        "fn size(x Self) i32"
        "**defer statement**"
        "**pattern test**"
        "Tested type: `Option[i32]`"
        "**return statement**"
        "**use declaration**"
        "use seq {range, Pair}"
        "v i32"
        "w i32")
    string(FIND "${response}" "${needle}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "LSP response did not contain ${needle}\n${response}")
    endif()
endforeach()
