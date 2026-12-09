#include "haze.h"
#include "haze_version.h"
#include "libqbe.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
#include <winreg.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

extern "C" const unsigned char haze_embedded_runtime_archive[];
extern "C" const unsigned long long haze_embedded_runtime_archive_size;
extern "C" const char haze_embedded_hlr[];
extern "C" const unsigned long long haze_embedded_hlr_size;

namespace fs = std::filesystem;

#ifndef HAZE_UQBE_REV
#define HAZE_UQBE_REV ""
#endif

namespace {

struct Options {
    std::string input;
    std::string output;
    std::string target;
    std::string cc;
    std::string runtime;
    bool emit_il = false;
    bool emit_asm = false;
    bool emit_obj = false;
    bool run = false;
    bool parallel = false;
    bool keep = false;
    bool verbose = false;
    bool dynamic = false;
    bool release = false;
    bool critic = false;
    bool strict = false;
    bool immix_real = true;
    bool syntax_check = false;
    bool format_write = false;
    bool format_check = false;
    bool format_stdin = false;
    bool doc_markdown = false;
    bool doc_asciidoc = false;
    std::string dependency_vcs;
    std::vector<std::string> link_dirs;
    std::vector<std::string> link_libs;
    std::vector<std::string> cc_flags;
    std::vector<std::pair<std::string, std::string>> defines;
};

void usage(FILE* f) {
    std::fprintf(f, "haze is a tool for managing haze source code.\n"
                    "\n"
                    "usage: haze [options] file.hz\n"
                    "       haze <command> [args]\n"
                    "\n"
                    "commands:\n"
                    "  build   [f.hz]    compile an executable; with no file, build the\n"
                    "                    entry point and settings from haze.toml\n"
                    "  run     [f.hz]    compile and run an executable\n"
                    "  prof    [f.hz]    profile a program and print per-function timings\n"
                    "  check   [f.hz]    parse and type-check without generating output\n"
                    "  fmt     [f.hz]    format a source file or every .hz file in a\n"
                    "                    directory recursively and print to stdout\n"
                    "  ast     [f.hz]    print the parsed syntax tree as a colored tree\n"

                    "  test    [path]    run tests in a file or directory\n"
                    "  lsp               run the language server on stdio\n"
                    "  ref               write HAZE_LANGUAGE_REFERENCE.adoc here\n"
                    "  init    [name]    create a new haze project\n"
                    "  add     [url]     add a git, veins, or svn dependency to ./lib\n"
                    "  remove  [name]    remove a dependency\n"
                    "  restore [name]    restore dependencies from haze.lock\n"
                    "  upgrade [name]    upgrade dependencies and refresh haze.lock\n"
                    "  install [path]    build a haze project and add its binary to PATH\n"
                    "  doc     [path]    generate module documentation\n"
                    "  version           print version\n"
                    "  doctor            show information about this installation\n"
                    "  about             print more information about haze\n"
                    "  uqbe              emit UQBE IL\n"
                    "  help    [cmd]     show help for a command\n"
                    "\n"
                    "options:\n"
                    "  -o file           output path (also -o:file)\n"
                    "  -target:name      UQBE target (amd64_sysv, amd64_apple, amd64_win,\n"
                    "                    arm64, arm64_apple, arm64_win, rv64)\n"
                    "  -S                stop after assembly\n"
                    "  -c                stop after object file\n"
                    "  -d                link dynamically (default is static)\n"
                    "  -release          omit runtime contract and invariant checks\n"
                    "  -critic           report contracts the verifier could not prove\n"
                    "  -strict           treat unproven contracts as compile errors\n"
                    "  -immix:mode       use the real immix collector or the ms subset\n"
                    "  -D:NAME=value     define a compile-time value for env.get_def\n"
                    "  -vcs:name         override dependency vcs (git, vn, svn)\n"
                    "  -keep             keep temporary files\n"
                    "  -cc:path          compiler used for assembly/linking\n"
                    "  -runtime:path     path to libhazert.a\n"
                    "  -L:dir            add a linker library search directory\n"
                    "  -l:lib            link an external C library\n"
                    "  -h                print this help\n"
                    "\n"
                    "run 'haze help <command>' for command-specific options.\n");
}

void compiler_options_help(FILE* f) {
    std::fprintf(f, "options:\n"
                    "  -o file           output path (also -o:file)\n"
                    "  -target:name      UQBE target (amd64_sysv, amd64_apple, amd64_win,\n"
                    "                    arm64, arm64_apple, arm64_win, rv64)\n"
                    "  -S                stop after assembly\n"
                    "  -c                stop after object file\n"
                    "  -d                link dynamically (default is static)\n"
                    "  -release          omit runtime contract and invariant checks\n"
                    "  -critic           report contracts the verifier could not prove\n"
                    "  -strict           treat unproven contracts as compile errors\n"
                    "  -immix:real       use the real immix collector (default)\n"
                    "  -immix:ms         use the mark-and-sweep subset\n"
                    "  -D:NAME=value     define a compile-time value for env.get_def\n"
                    "  -keep             keep temporary files\n"
                    "  -cc:path          compiler used for assembly/linking\n"
                    "  -runtime:path     path to libhazert.a\n"
                    "  -L:dir            add a linker library search directory\n"
                    "  -l:lib            link an external C library\n");
}

int command_help(const std::string& name) {
    FILE* f = stdout;
    if (name.empty()) {
        usage(f);
        return 0;
    }
    if (name == "build" || name == "run" || name == "check" || name == "compile" || name == "asm" ||
        name == "uqbe") {
        std::fprintf(f, "usage: haze %s [options] [file.hz]\n\n", name.c_str());
        if (name == "build")
            std::fprintf(f, "Compile a haze program. With no file, the entry point and\n"
                            "settings are read from haze.toml.\n\n");
        else if (name == "run")
            std::fprintf(f, "Compile and run a haze program.\n\n");
        else if (name == "check")
            std::fprintf(f, "Parse and type-check a program without generating output.\n\n");
        else if (name == "asm")
            std::fprintf(f, "Emit assembly for a haze program.\n\n");
        else if (name == "uqbe")
            std::fprintf(f, "Emit UQBE IL for a haze program.\n\n");
        else
            std::fprintf(f, "Compile a haze program.\n\n");
        compiler_options_help(f);
        return 0;
    }
    if (name == "prof") {
        std::fprintf(f, "usage: haze prof [options] <file.hz> [args-to-main]\n"
                        "\n"
                        "Compile a program with function timing instrumentation, run it,\n"
                        "and print a table of the time spent in each function. Arguments\n"
                        "after the source file are passed to the program's main function.\n"
                        "\n"
                        "options:\n"
                        "  -target:name      UQBE target\n"
                        "  -release          omit runtime contract and invariant checks\n"
                        "  -critic           report contracts the verifier could not prove\n"
                        "  -strict           treat unproven contracts as compile errors\n"
                        "  -immix:real       use the real immix collector (default)\n"
                        "  -immix:ms         use the mark-and-sweep subset\n"
                        "  -D:NAME=value     define a compile-time value for env.get_def\n"
                        "  -keep             keep temporary files\n"
                        "  -cc:path          compiler used for assembly/linking\n"
                        "  -runtime:path     path to libhazert.a\n"
                        "  -L:dir            add a linker library search directory\n"
                        "  -l:lib            link an external C library\n");
        return 0;
    }
    if (name == "fmt") {
        std::fprintf(f, "usage: haze fmt [-w] [-fcheck] [-stdin] <file.hz|dir>\n"
                        "\n"
                        "Format a haze source file or every .hz file in a directory\n"
                        "recursively. By default the formatted source is written to stdout.\n"
                        "\n"
                        "options:\n"
                        "  -w       write the formatted output back to the file(s)\n"
                        "  -fcheck  fail if any file is not already formatted\n"
                        "  -stdin   read source from standard input (takes no file)\n");
        return 0;
    }
    if (name == "ast") {
        std::fprintf(f, "usage: haze ast <file.hz>\n"
                        "\n"
                        "Print the parsed syntax tree as a colored tree.\n");
        return 0;
    }
    if (name == "test") {
        std::fprintf(f, "usage: haze test [-parallel] <path>\n"
                        "\n"
                        "Run tests in a source file or directory.\n"
                        "\n"
                        "options:\n"
                        "  -parallel  run test files concurrently\n");
        return 0;
    }
    if (name == "doc") {
        std::fprintf(f, "usage: haze doc [-md|-adoc] [-o file] <path>\n"
                        "\n"
                        "Generate module documentation. HTML is emitted by default.\n"
                        "\n"
                        "options:\n"
                        "  -md      emit markdown documentation\n"
                        "  -adoc    emit asciidoc documentation\n"
                        "  -o file  output path (also -o:file)\n");
        return 0;
    }
    if (name == "lsp") {
        std::fprintf(f, "usage: haze lsp\n\nRun the language server on stdio.\n");
        return 0;
    }
    if (name == "ref") {
        std::fprintf(f, "usage: haze ref\n\n"
                        "Write HAZE_LANGUAGE_REFERENCE.adoc in the current directory.\n");
        return 0;
    }
    if (name == "init") {
        std::fprintf(f, "usage: haze init [name]\n\n"
                        "Create a new haze project in the current directory, or in a\n"
                        "new directory called <name>.\n");
        return 0;
    }
    if (name == "add") {
        std::fprintf(f, "usage: haze add <url> [name]\n"
                        "\n"
                        "Add a git, veins, or svn dependency to ./lib.\n"
                        "\n"
                        "options:\n"
                        "  -vcs:name  override dependency vcs (git, vn, svn)\n");
        return 0;
    }
    if (name == "remove") {
        std::fprintf(f, "usage: haze remove <name>\n\nRemove a dependency.\n");
        return 0;
    }
    if (name == "restore") {
        std::fprintf(f, "usage: haze restore [name]\n\n"
                        "Restore dependencies from haze.lock.\n");
        return 0;
    }
    if (name == "upgrade") {
        std::fprintf(f, "usage: haze upgrade [name]\n\n"
                        "Upgrade dependencies and refresh haze.lock.\n");
        return 0;
    }
    if (name == "install") {
        std::fprintf(f, "usage: haze install <url|dir>\n"
                        "       haze install .\n"
                        "\n"
                        "Clone a haze project (git, veins, or svn), build it, and add\n"
                        "the resulting binary to your PATH. With a local directory or\n"
                        "'.', the project in that directory is built in place.\n"
                        "\n"
                        "options:\n"
                        "  -vcs:name  override the version control system (git, vn, svn)\n"
                        "\n"
                        "compiler options such as -release and -target:name are\n"
                        "forwarded to the build.\n");
        return 0;
    }
    if (name == "version") {
        std::fprintf(f, "usage: haze version\n\nPrint the compiler version.\n");
        return 0;
    }
    if (name == "doctor") {
        std::fprintf(f, "usage: haze doctor\n\n"
                        "Show information about the haze installation, toolchain,\n"
                        "runtime, and current project.\n");
        return 0;
    }
    if (name == "about") {
        std::fprintf(f, "usage: haze about\n\nPrint more information about haze.\n");
        return 0;
    }
    if (name == "help") {
        std::fprintf(f, "usage: haze help [command]\n\n"
                        "Show help for a command.\n");
        return 0;
    }
    std::fprintf(stderr, "haze: unknown command '%s' (try -h)\n", name.c_str());
    return 2;
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read '" + p.string() + "'");
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file(const fs::path& p, const std::string& s) {
    std::ofstream out(p, std::ios::binary);
    if (!out)
        throw std::runtime_error("cannot write '" + p.string() + "'");
    out << s;
}

std::string trim_copy(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        b++;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        e--;
    return s.substr(b, e - b);
}

std::string invert_cc(const std::string& cc) {
    if (cc == "e" || cc == "z")
        return "ne";
    if (cc == "ne" || cc == "nz")
        return "e";
    if (cc == "l")
        return "ge";
    if (cc == "ge")
        return "l";
    if (cc == "g")
        return "le";
    if (cc == "le")
        return "g";
    if (cc == "b" || cc == "c")
        return "ae";
    if (cc == "ae" || cc == "nb" || cc == "nc")
        return "b";
    if (cc == "a")
        return "be";
    if (cc == "be")
        return "a";
    if (cc == "s")
        return "ns";
    if (cc == "ns")
        return "s";
    if (cc == "o")
        return "no";
    if (cc == "no")
        return "o";
    if (cc == "p")
        return "np";
    if (cc == "np")
        return "p";
    return {};
}

// QBE emits the wide magic constants used by constant division next to every
// multiply.  They are loop invariant, so keep the two that fit in otherwise
// unused scratch registers at the top of the loop instead.
bool hoist_loop_constants(std::vector<std::string>& lines) {
    std::vector<std::string> regs;
    for (const char* reg : {"%r10", "%r11"}) {
        bool used = false;
        for (auto& line : lines)
            if (line.find(reg) != std::string::npos) {
                used = true;
                break;
            }
        if (!used)
            regs.push_back(reg);
    }
    if (regs.empty())
        return false;

    std::unordered_map<std::string, size_t> labels;
    std::vector<size_t> label_lines;
    for (size_t i = 0; i < lines.size(); i++) {
        std::string s = trim_copy(lines[i]);
        if (!s.empty() && s.back() == ':') {
            labels[s.substr(0, s.size() - 1)] = i;
            label_lines.push_back(i);
        }
    }
    std::sort(label_lines.begin(), label_lines.end());

    struct Region {
        size_t start;
        size_t end;
    };
    std::vector<Region> regions;
    for (size_t k = 0; k < label_lines.size(); k++) {
        size_t start = label_lines[k];
        size_t limit = k + 1 < label_lines.size() ? label_lines[k + 1] : lines.size();
        size_t last = start;
        for (size_t i = start + 1; i < limit; i++) {
            std::string s = trim_copy(lines[i]);
            if (!s.empty() && s[0] != '.' && s[0] != '#' && s.rfind("/*", 0) != 0)
                last = i;
        }
        if (last == start)
            continue;
        std::string s = trim_copy(lines[last]);
        if (s.empty() || s[0] != 'j')
            continue;
        size_t sp = s.find_first_of(" \t");
        if (sp == std::string::npos)
            continue;
        std::string target = trim_copy(s.substr(sp));
        auto it = labels.find(target);
        if (it != labels.end() && it->second <= start)
            regions.push_back({start, last});
    }
    std::sort(regions.begin(), regions.end(),
              [](const Region& a, const Region& b) { return a.start < b.start; });

    bool changed = false;
    std::vector<std::pair<size_t, std::vector<std::string>>> inserts;
    for (auto& region : regions) {
        bool has_call = false;
        for (size_t i = region.start; i <= region.end; i++)
            if (trim_copy(lines[i]).find("call") != std::string::npos) {
                has_call = true;
                break;
            }
        if (has_call)
            continue;

        std::vector<std::pair<std::string, std::string>> hoisted;
        std::vector<std::string> moves;
        for (size_t i = region.start; i <= region.end && hoisted.size() < regs.size(); i++) {
            std::string s = trim_copy(lines[i]);
            bool mov = s.rfind("movq $", 0) == 0 || s.rfind("movabsq $", 0) == 0;
            if (!mov || s.size() < 8 || s.compare(s.size() - 6, 6, ", %rdx") != 0)
                continue;
            size_t dollar = s.find('$');
            size_t comma = s.find(',', dollar);
            if (dollar == std::string::npos || comma == std::string::npos)
                continue;
            std::string imm = trim_copy(s.substr(dollar, comma - dollar));

            bool feeds_mul = false;
            for (size_t j = i + 1; j <= region.end && j < i + 12; j++) {
                std::string t = trim_copy(lines[j]);
                if (t == "mulq %rdx" || t == "imulq %rdx") {
                    feeds_mul = true;
                    break;
                }
                if (t.find("%rdx") != std::string::npos || t.find("%edx") != std::string::npos)
                    break;
            }
            if (!feeds_mul)
                continue;

            bool seen = false;
            for (auto& h : hoisted)
                if (h.first == imm)
                    seen = true;
            if (seen)
                continue;
            std::string reg = regs[hoisted.size()];
            hoisted.push_back({imm, reg});
            moves.push_back("\tmovq " + imm + ", " + reg);
        }
        if (hoisted.empty())
            continue;

        std::string pending;
        for (size_t i = region.start; i <= region.end; i++) {
            std::string s = trim_copy(lines[i]);
            if (s.rfind("movq $", 0) == 0 || s.rfind("movabsq $", 0) == 0) {
                size_t dollar = s.find('$');
                size_t comma = s.find(',', dollar);
                if (dollar != std::string::npos && comma != std::string::npos &&
                    s.compare(s.size() - 6, 6, ", %rdx") == 0) {
                    std::string imm = trim_copy(s.substr(dollar, comma - dollar));
                    for (auto& h : hoisted)
                        if (h.first == imm) {
                            lines[i].clear();
                            pending = h.second;
                            changed = true;
                            break;
                        }
                }
            }
            if (pending.empty())
                continue;
            if (s == "mulq %rdx" || s == "imulq %rdx") {
                lines[i] = "\t" + s.substr(0, s.size() - 4) + pending;
                pending.clear();
            }
        }
        inserts.push_back({region.start, moves});
    }

    std::sort(inserts.begin(), inserts.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    for (auto& insert : inserts)
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert.first + 1),
                     insert.second.begin(), insert.second.end());
    return changed;
}

// QBE sometimes materialises a comparison into an 8-bit flag result before
// branching because its scheduler moved an address computation between the
// compare and the jump.  That turns one conditional branch into
// setcc/movzbl/test/jcc.  Fold the sequence back into a direct branch.  Both
// setcc and movzbl preserve flags, so the compare immediately above still
// supplies the condition.
void peephole_amd64(const fs::path& p) {
    std::string text = read_file(p);
    std::vector<std::string> lines;
    {
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line))
            lines.push_back(line);
    }
    bool changed = false;
    for (size_t i = 1; i + 3 < lines.size(); i++) {
        std::string s0 = trim_copy(lines[i]);
        std::string s1 = trim_copy(lines[i + 1]);
        std::string s2 = trim_copy(lines[i + 2]);
        std::string s3 = trim_copy(lines[i + 3]);
        if (s0.rfind("set", 0) != 0)
            continue;
        size_t sp = s0.find_first_of(" \t", 3);
        if (sp == std::string::npos)
            continue;
        std::string cc = s0.substr(3, sp - 3);
        std::string src = trim_copy(s0.substr(sp));
        if (src.size() < 2 || src[0] != '%')
            continue;

        std::string mov_prefix = "movzbl " + src + ", ";
        if (s1.rfind(mov_prefix, 0) != 0)
            continue;
        std::string dst = s1.substr(mov_prefix.size());
        if (s2 != "testl " + dst + ", " + dst)
            continue;
        if (s3.rfind("jz ", 0) != 0 && s3.rfind("jnz ", 0) != 0)
            continue;

        std::string prev = trim_copy(lines[i - 1]);
        if (prev.rfind("cmp", 0) != 0 && prev.rfind("test", 0) != 0)
            continue;

        bool jump_if_zero = s3.rfind("jz ", 0) == 0;
        std::string jcc = jump_if_zero ? invert_cc(cc) : cc;
        if (jcc.empty())
            continue;
        std::string target = trim_copy(s3.substr(jump_if_zero ? 3 : 4));
        if (target.empty() || target[0] != '.')
            continue;

        // The flag value must not be live on the fallthrough path; otherwise
        // removing the mov/test would lose a real value.  Walk forward until
        // the physical register is either read (the value is live) or written
        // again (the value is dead).  Merely appearing later is fine: scratch
        // registers are redefined by the next unrolled comparison.
        std::string base = src;
        if (base.size() >= 3 && base[0] == '%' && base[1] == 'r') {
            char last = base.back();
            if ((last == 'b' || last == 'w' || last == 'd') &&
                std::isdigit(static_cast<unsigned char>(base[base.size() - 2])))
                base.pop_back();
        }
        auto mentions = [&base](const std::string& line) {
            size_t pos = 0;
            while ((pos = line.find(base, pos)) != std::string::npos) {
                size_t end = pos + base.size();
                if (end >= line.size())
                    return true;
                if (line[end] != 'b' && line[end] != 'w' && line[end] != 'd' &&
                    !std::isalnum(static_cast<unsigned char>(line[end])))
                    return true;
                if ((line[end] == 'b' || line[end] == 'w' || line[end] == 'd') &&
                    (end + 1 >= line.size() ||
                     !std::isalnum(static_cast<unsigned char>(line[end + 1]))))
                    return true;
                pos = end;
            }
            return false;
        };

        bool used_after = false;
        for (size_t j = i + 4; j < lines.size(); j++) {
            std::string next = trim_copy(lines[j]);
            if (next.rfind("/* end function", 0) == 0)
                break;
            if (next.empty() || next.back() == ':' || next[0] == '#')
                continue;
            bool m = mentions(next);
            if (!m)
                continue;
            size_t nsp = next.find_first_of(" \t");
            std::string mnem = nsp == std::string::npos ? next : next.substr(0, nsp);
            std::string ops = nsp == std::string::npos ? std::string() : trim_copy(next.substr(nsp));
            if (mnem.rfind("set", 0) == 0) {
                // Redefines the low byte of the register: the old value is dead.
                break;
            }
            bool is_branch = !mnem.empty() && (mnem[0] == 'j' || mnem == "call" ||
                                               mnem == "callq" || mnem == "ret" ||
                                               mnem == "retq");
            if (is_branch) {
                used_after = true;
                break;
            }
            size_t comma = ops.rfind(',');
            if (comma == std::string::npos) {
                // Single explicit operand reads and writes it.
                used_after = true;
                break;
            }
            std::string sources = ops.substr(0, comma);
            std::string dest = trim_copy(ops.substr(comma + 1));
            if (mentions(sources)) {
                used_after = true;
                break;
            }
            if (mentions(dest))
                break;
            used_after = true;
            break;
        }
        if (used_after)
            continue;

        lines[i] = "\tj" + jcc + "\t" + target;
        lines[i + 1].clear();
        lines[i + 2].clear();
        lines[i + 3].clear();
        i += 3;
        changed = true;
    }
    changed = hoist_loop_constants(lines) || changed;
    if (!changed)
        return;
    std::ostringstream out;
    for (auto& line : lines)
        if (!line.empty())
            out << line << '\n';
    write_file(p, out.str());
}

void write_embedded_runtime(const fs::path& p) {
    std::ofstream out(p, std::ios::binary);
    if (!out)
        throw std::runtime_error("cannot write '" + p.string() + "'");
    out.write(reinterpret_cast<const char*>(haze_embedded_runtime_archive),
              static_cast<std::streamsize>(haze_embedded_runtime_archive_size));
    if (!out)
        throw std::runtime_error("cannot write '" + p.string() + "'");
}

std::string shell_quote(const std::string& s) {
#if defined(_WIN32)
    std::string out = "\"";
    for (char c : s) {
        if (c == '"')
            out += "\\\"";
        else
            out.push_back(c);
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";
        else
            out.push_back(c);
    }
    out += "'";
    return out;
#endif
}

std::string capture_command(const std::string& command) {
#if defined(_WIN32)
    std::FILE* pipe = _popen(command.c_str(), "r");
#else
    std::FILE* pipe = popen(command.c_str(), "r");
#endif
    if (!pipe)
        return {};
    std::string out;
    char buffer[256];
    size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0)
        out.append(buffer, count);
#if defined(_WIN32)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
        out.pop_back();
    return out;
}

std::string first_line(const std::string& text) {
    size_t end = text.find('\n');
    std::string line = end == std::string::npos ? text : text.substr(0, end);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
        line.pop_back();
    return line;
}

std::string tool_version(const std::string& tool) {
    if (tool.empty())
        return {};
    return first_line(capture_command(shell_quote(tool) + " --version 2>&1"));
}

std::string host_os() {
#if defined(_WIN32)
    std::string info = first_line(trim_copy(capture_command("ver")));
    return info.empty() ? "Windows" : info;
#else
    std::string info = trim_copy(capture_command("uname -srm"));
    if (!info.empty())
        return info;
#if defined(__linux__)
    return "Linux";
#elif defined(__APPLE__)
    return "macOS";
#elif defined(__FreeBSD__)
    return "FreeBSD";
#else
    return "unknown";
#endif
#endif
}

std::string host_arch() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#elif defined(__riscv) && __riscv_xlen == 64
    return "riscv64";
#else
    return "unknown";
#endif
}

std::string format_file_time(const fs::path& path) {
    std::error_code ec;
    auto stamp = fs::last_write_time(path, ec);
    if (ec)
        return "unknown";
    auto system_stamp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        stamp - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    std::time_t seconds = std::chrono::system_clock::to_time_t(system_stamp);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char buffer[64];
    if (std::strftime(buffer, sizeof(buffer), "%a %d %b %H:%M:%S %Y", &local) == 0)
        return "unknown";
    return buffer;
}

std::string cpu_model() {
#if defined(_WIN32)
    char buffer[512];
    DWORD size = sizeof(buffer);
    LONG result =
        RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     "ProcessorNameString", RRF_RT_REG_SZ, nullptr, buffer, &size);
    if (result == ERROR_SUCCESS) {
        std::string name = trim_copy(buffer);
        if (!name.empty())
            return name;
    }
    if (const char* identifier = std::getenv("PROCESSOR_IDENTIFIER"); identifier && *identifier)
        return identifier;
    return "unknown";
#elif defined(__APPLE__)
    std::string name = trim_copy(capture_command("sysctl -n machdep.cpu.brand_string"));
    if (!name.empty())
        return name;
    name = trim_copy(capture_command("sysctl -n hw.model"));
    return name.empty() ? "unknown" : name;
#else
    std::ifstream info("/proc/cpuinfo");
    std::string line;
    std::string fallback;
    while (std::getline(info, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        std::string key = trim_copy(line.substr(0, colon));
        std::string value = trim_copy(line.substr(colon + 1));
        if (value.empty())
            continue;
        if (key == "model name")
            return value;
        if ((key == "Hardware" || key == "Model") && fallback.empty())
            fallback = value;
    }
    return fallback.empty() ? "unknown" : fallback;
#endif
}

struct MemoryInfo {
    double available_gb = 0.0;
    double total_gb = 0.0;
    bool valid = false;
};

MemoryInfo memory_info() {
    constexpr double bytes_per_gb = 1073741824.0;
    constexpr double kb_per_gb = 1048576.0;
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
        MemoryInfo info;
        info.available_gb = static_cast<double>(status.ullAvailPhys) / bytes_per_gb;
        info.total_gb = static_cast<double>(status.ullTotalPhys) / bytes_per_gb;
        info.valid = info.total_gb > 0.0;
        return info;
    }
#elif defined(__APPLE__)
    uint64_t total_bytes = 0;
    size_t size = sizeof(total_bytes);
    if (sysctlbyname("hw.memsize", &total_bytes, &size, nullptr, 0) == 0 && total_bytes > 0) {
        uint64_t available_bytes = 0;
        vm_statistics64_data_t vm{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                              reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
            vm_size_t page_size = 0;
            if (host_page_size(mach_host_self(), &page_size) == KERN_SUCCESS) {
                uint64_t free_pages = static_cast<uint64_t>(vm.free_count) +
                                      static_cast<uint64_t>(vm.inactive_count) +
                                      static_cast<uint64_t>(vm.speculative_count);
                available_bytes = free_pages * static_cast<uint64_t>(page_size);
            }
        }
        MemoryInfo info;
        info.available_gb = static_cast<double>(available_bytes) / bytes_per_gb;
        info.total_gb = static_cast<double>(total_bytes) / bytes_per_gb;
        info.valid = true;
        return info;
    }
#else
    std::ifstream in("/proc/meminfo");
    std::string key;
    uint64_t value = 0;
    std::string unit;
    uint64_t total_kb = 0;
    uint64_t available_kb = 0;
    uint64_t free_kb = 0;
    uint64_t buffers_kb = 0;
    uint64_t cached_kb = 0;
    while (in >> key >> value >> unit) {
        if (key == "MemTotal:")
            total_kb = value;
        else if (key == "MemAvailable:")
            available_kb = value;
        else if (key == "MemFree:")
            free_kb = value;
        else if (key == "Buffers:")
            buffers_kb = value;
        else if (key == "Cached:")
            cached_kb = value;
        std::string rest;
        std::getline(in, rest);
    }
    if (available_kb == 0)
        available_kb = free_kb + buffers_kb + cached_kb;
    if (total_kb > 0) {
        MemoryInfo info;
        info.available_gb = static_cast<double>(available_kb) / kb_per_gb;
        info.total_gb = static_cast<double>(total_kb) / kb_per_gb;
        info.valid = true;
        return info;
    }
#endif
    return {};
}

std::string format_gb(double gigabytes) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2fGB", gigabytes);
    return buffer;
}

int run_tool(const std::vector<std::string>& argv, bool verbose) {
    std::ostringstream cmd;
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
    if (verbose)
        std::fprintf(stderr, "+ %s\n", cmd.str().c_str());
    int rc = std::system(cmd.str().c_str());
#if defined(_WIN32)
    return rc;
#else
    if (rc == -1)
        return 1;
    if (WIFEXITED(rc))
        return WEXITSTATUS(rc);
    return 1;
#endif
}

bool is_executable_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

std::string find_in_path(const std::string& name) {
    fs::path direct(name);
    if (direct.has_parent_path()) {
        std::error_code ec;
        if (fs::is_regular_file(direct, ec))
            return fs::absolute(direct).string();
        return {};
    }
    const char* path = std::getenv("PATH");
    if (!path)
        return {};
#if defined(_WIN32)
    char sep = ';';
#else
    char sep = ':';
#endif
    std::string all(path);
    size_t start = 0;
    while (start <= all.size()) {
        size_t end = all.find(sep, start);
        if (end == std::string::npos)
            end = all.size();
        fs::path dir = all.substr(start, end - start);
        if (!dir.empty()) {
            fs::path cand = dir / name;
            if (is_executable_file(cand))
                return cand.string();
#if defined(_WIN32)
            cand = dir / (name + ".exe");
            if (is_executable_file(cand))
                return cand.string();
#endif
        }
        if (end == all.size())
            break;
        start = end + 1;
    }
    return {};
}

fs::path executable_path(const char* argv0) {
    std::error_code ec;
    fs::path p = argv0 && *argv0 ? fs::path(argv0) : fs::path("haze");
    if (!p.has_parent_path()) {
        std::string found = find_in_path(p.string());
        if (!found.empty())
            p = found;
    }
    p = fs::absolute(p, ec);
    if (ec)
        p = fs::path(argv0 ? argv0 : "haze");
    p = fs::weakly_canonical(p, ec);
    return p;
}

fs::path executable_dir(const char* argv0) {
    return executable_path(argv0).parent_path();
}

fs::path find_project_root(const fs::path& start) {
    std::string root = haze::find_manifest_root(start.string());
    return root.empty() ? fs::path() : fs::path(root);
}

void apply_project_root(const fs::path& input) {
    fs::path root = find_project_root(input);
    if (!root.empty())
        haze::set_project_root(root.string());
}

std::string resolve_from_root(const fs::path& root, const std::string& path) {
    fs::path candidate(path);
    if (candidate.is_absolute())
        return path;
    return (root / candidate).lexically_normal().string();
}

void apply_build_config(Options& opt, const haze::Manifest& manifest, const fs::path& root) {
    const haze::BuildConfig& build = manifest.build;
    if (opt.target.empty())
        opt.target = build.target;
    if (opt.cc.empty() && !build.cc.empty()) {
        bool has_separator =
            build.cc.find('/') != std::string::npos || build.cc.find('\\') != std::string::npos;
        opt.cc = has_separator ? resolve_from_root(root, build.cc) : build.cc;
    }
    if (opt.runtime.empty() && !build.runtime.empty())
        opt.runtime = resolve_from_root(root, build.runtime);
    if (build.release)
        opt.release = true;
    if (build.dynamic)
        opt.dynamic = true;

    std::vector<std::string> link_dirs;
    for (auto& dir : build.lib_dirs)
        link_dirs.push_back(resolve_from_root(root, dir));
    link_dirs.insert(link_dirs.end(), opt.link_dirs.begin(), opt.link_dirs.end());
    opt.link_dirs = std::move(link_dirs);

    std::vector<std::string> link_libs = build.libs;
    link_libs.insert(link_libs.end(), opt.link_libs.begin(), opt.link_libs.end());
    opt.link_libs = std::move(link_libs);

    opt.cc_flags.insert(opt.cc_flags.begin(), build.cc_flags.begin(), build.cc_flags.end());
}

bool load_project_config(Options& opt, const fs::path& probe, fs::path& root) {
    root = find_project_root(probe);
    if (root.empty())
        return true;
    haze::Manifest manifest;
    if (!haze::load_manifest(root.string(), manifest))
        return false;
    apply_build_config(opt, manifest, root);
    return true;
}

std::string find_runtime(const Options& o, const fs::path& exe_dir, const fs::path& tmp) {
    if (!o.runtime.empty()) {
        if (!is_executable_file(o.runtime))
            throw std::runtime_error("runtime archive not found: " + o.runtime);
        return fs::absolute(o.runtime).string();
    }
    if (const char* env = std::getenv("HAZE_RUNTIME")) {
        if (*env && is_executable_file(env))
            return fs::absolute(env).string();
    }
    std::vector<fs::path> dirs = {exe_dir, exe_dir / ".." / "lib", exe_dir / ".." / "lib" / "haze",
                                  fs::current_path()};
    const char* names[] = {"libhazert.a", "hazert.lib", "libhazert.lib", "hazert.o"};
    for (auto& d : dirs) {
        for (const char* n : names) {
            fs::path p = d / n;
            std::error_code ec;
            if (fs::is_regular_file(p, ec))
                return fs::weakly_canonical(p, ec).string();
        }
    }

    fs::path embedded = tmp / "libhazert.a";
    write_embedded_runtime(embedded);
    return embedded.string();
}

std::string find_cc(const Options& o) {
    if (!o.cc.empty()) {
        std::string p = find_in_path(o.cc);
        if (p.empty())
            throw std::runtime_error("C compiler not found: " + o.cc);
        return p;
    }
    if (const char* env = std::getenv("HAZE_CC")) {
        if (*env) {
            std::string p = find_in_path(env);
            if (!p.empty())
                return p;
        }
    }
    if (const char* env = std::getenv("CC")) {
        if (*env) {
            std::string p = find_in_path(env);
            if (!p.empty())
                return p;
        }
    }
    const char* tries[] = {
#if defined(_WIN32)
        "clang", "gcc", "cc", "cl"
#else
        "cc", "clang", "gcc"
#endif
    };
    for (const char* t : tries) {
        std::string p = find_in_path(t);
        if (!p.empty())
            return p;
    }
    throw std::runtime_error("no C compiler found; pass -cc:path");
}

std::string doctor_runtime(const fs::path& exe_dir) {
    if (const char* env = std::getenv("HAZE_RUNTIME"); env && *env && is_executable_file(env))
        return fs::absolute(env).string();
    std::vector<fs::path> dirs = {exe_dir, exe_dir / ".." / "lib", exe_dir / ".." / "lib" / "haze",
                                  fs::current_path()};
    const char* names[] = {"libhazert.a", "hazert.lib", "libhazert.lib", "hazert.o"};
    for (auto& dir : dirs) {
        for (const char* name : names) {
            fs::path candidate = dir / name;
            std::error_code ec;
            if (fs::is_regular_file(candidate, ec))
                return fs::weakly_canonical(candidate, ec).string();
        }
    }
    return "embedded";
}

int run_doctor(const char* argv0) {
    fs::path binary = executable_path(argv0);
    fs::path exe_dir = binary.parent_path();

    auto line = [](const char* key, const std::string& value) {
        std::printf("%-16s%s\n", key, value.c_str());
    };

    std::string version = "v" HAZE_VERSION;
    if (HAZE_VEINS_HASH[0]) {
        version += " ";
        version += HAZE_VEINS_HASH;
    }
    line("haze", version);
    line("os", host_os());
    line("arch", host_arch());
    line("cpu", cpu_model());
    unsigned cores = std::thread::hardware_concurrency();
    line("cores", cores ? std::to_string(cores) + " logical" : "unknown");
    MemoryInfo memory = memory_info();
    line("memory", memory.valid ? format_gb(memory.available_gb) + " available / " +
                                      format_gb(memory.total_gb) + " total"
                                : "unknown");

    std::string uqbe_rev = HAZE_UQBE_REV;
    if (uqbe_rev.size() > 12)
        uqbe_rev.resize(12);
    line("uqbe", "embedded" + std::string(uqbe_rev.empty() ? "" : " (" + uqbe_rev + ")"));
    line("uqbe target", qbe_default_target());
    line("uqbe targets", qbe_target_list());

    std::string cc = "not found";
    try {
        std::string cc_path = find_cc(Options{});
        std::string cc_version = tool_version(cc_path);
        cc = cc_version.empty() ? cc_path : cc_version;
    } catch (const std::exception&) {
    }
    line("cc", cc);

    std::string clang = tool_version(find_in_path("clang"));
    line("clang", clang.empty() ? "not found" : clang);

    line("runtime", doctor_runtime(exe_dir));

    fs::path hazelib = exe_dir / "hazelib";
    std::error_code ec;
    line("hazelib",
         fs::is_directory(hazelib, ec) ? hazelib.string() : "not found (" + hazelib.string() + ")");

    line("install", exe_dir.string());
    line("binary", binary.string());
    line("modified", format_file_time(binary));

    std::string git = capture_command("git --version");
    line("git", git.empty() ? "not found" : git);

    std::string svn_path = find_in_path("svn");
    std::string svn =
        svn_path.empty() ? "" : first_line(capture_command(shell_quote(svn_path) + " --version"));
    line("svn", svn.empty() ? "not found" : svn);

    std::string vn_path = find_in_path("vn");
    std::string vn =
        vn_path.empty() ? "" : first_line(capture_command(shell_quote(vn_path) + " version"));
    line("vn", vn.empty() ? "not found" : vn);

    line("cwd", fs::current_path().string());

    fs::path project = find_project_root(fs::current_path());
    line("project", project.empty() ? "not found" : project.string());
    return 0;
}

std::string default_output(const std::string& input, const char* ext) {
    fs::path p(input);
    p.replace_extension(ext);
    return p.string();
}

#if defined(_WIN32)
unsigned long process_id() {
    return static_cast<unsigned long>(_getpid());
}
#else
unsigned long process_id() {
    return static_cast<unsigned long>(getpid());
}
#endif

fs::path make_temp_dir() {
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    if (ec)
        base = fs::current_path();
    base /= "haze";
    fs::create_directories(base, ec);
    for (int i = 0; i < 1000; i++) {
        fs::path p = base / ("work-" + std::to_string(process_id()) + "-" + std::to_string(i));
        if (fs::create_directory(p, ec))
            return p;
    }
    throw std::runtime_error("cannot create temporary directory");
}

std::string paint(const std::string& text, const char* code, bool color) {
    if (!color || !code)
        return text;
    return std::string(code) + text + "\x1b[0m";
}

std::string format_error(const std::string& file, const std::string& source, const haze::Error& e) {
    return haze::format_source_error(file, source, e, haze::color_enabled(stderr));
}

std::string format_warning(const std::string& file, const haze::Warning& w) {
    bool color = haze::color_enabled(stderr);
    std::ostringstream ss;
    ss << file << ':' << w.pos.line << ':' << w.pos.col << ": ";
    if (w.critic)
        ss << paint("critic", "\x1b[38;5;208m", color) << ": " << w.message;
    else
        ss << paint("warning", "\x1b[1;33m", color) << ": " << w.message;
    for (auto& note : w.notes)
        ss << "\n  " << paint("* note: ", "\x1b[96m", color) << note;
    return ss.str();
}

void print_warnings(const std::string& file, const haze::Program& program) {
    for (auto& w : program.warnings)
        std::fprintf(stderr, "%s\n", format_warning(file, w).c_str());
}

std::string unique_name(std::unordered_set<std::string>& names, const std::string& base) {
    std::string name = base;
    int suffix = 0;
    while (names.count(name))
        name = base + "_" + std::to_string(++suffix);
    names.insert(name);
    return name;
}

haze::ExprPtr make_var_expr(const std::string& name) {
    auto e = std::make_unique<haze::Expr>();
    e->kind = haze::Expr::Kind::Var;
    e->text = name;
    return e;
}

haze::ExprPtr make_string_expr(const std::string& text) {
    auto e = std::make_unique<haze::Expr>();
    e->kind = haze::Expr::Kind::String;
    e->text = text;
    return e;
}

haze::ExprPtr make_call_expr(const std::string& name, haze::ExprPtr arg = nullptr) {
    auto e = std::make_unique<haze::Expr>();
    e->kind = haze::Expr::Kind::Call;
    e->lhs = make_var_expr(name);
    if (arg)
        e->args.push_back(std::move(arg));
    return e;
}

haze::StmtPtr make_expr_stmt(haze::ExprPtr expr) {
    auto s = std::make_unique<haze::Stmt>();
    s->kind = haze::Stmt::Kind::Expr;
    s->expr = std::move(expr);
    return s;
}

size_t prepare_test_program(haze::Program& program) {
    std::unordered_set<std::string> names;
    for (auto& fn : program.functions)
        names.insert(fn->name);

    if (names.count("main")) {
        for (auto& fn : program.functions) {
            if (fn->name == "main") {
                names.erase("main");
                fn->name = unique_name(names, "__haze_user_main");
                break;
            }
        }
    }

    std::string test_ok_name = unique_name(names, "__haze_test_ok");
    auto test_ok = std::make_unique<haze::Function>();
    test_ok->name = test_ok_name;
    test_ok->ret = haze::t_void();
    test_ok->module = program.module;
    test_ok->is_extern = true;
    test_ok->extern_symbol = "haze_test_ok";
    haze::Param test_ok_param;
    test_ok_param.name = "name";
    test_ok_param.type = haze::t_str();
    test_ok->params.push_back(test_ok_param);
    program.functions.push_back(std::move(test_ok));

    size_t count = program.tests.size();
    auto main = std::make_unique<haze::Function>();
    main->name = "main";
    main->ret = haze::t_void();
    main->module = program.module;
    main->body = std::make_unique<haze::Block>();

    for (size_t i = 0; i < count; i++) {
        auto test = std::move(program.tests[i]);
        std::string fn_name = unique_name(names, "__haze_test_" + std::to_string(i));

        auto fn = std::make_unique<haze::Function>();
        fn->name = fn_name;
        fn->ret = haze::t_void();
        fn->body = std::move(test->body);
        fn->pos = test->pos;
        fn->module = program.module;
        fn->is_test = true;
        fn->test_name = test->name;
        program.functions.push_back(std::move(fn));

        main->body->stmts.push_back(make_expr_stmt(make_call_expr(fn_name)));
        main->body->stmts.push_back(
            make_expr_stmt(make_call_expr(test_ok_name, make_string_expr(test->name))));
    }

    program.functions.push_back(std::move(main));
    program.tests.clear();
    return count;
}

int compile_program(haze::Program& program, Options& opt, const fs::path& input,
                    const std::string& target, const fs::path& exe_dir) {
    std::string il = haze::generate_qbe(program, input.filename().string());

    if (opt.emit_il) {
        std::string out = opt.output.empty() ? default_output(opt.input, ".ssa") : opt.output;
        if (out == "-")
            std::fwrite(il.data(), 1, il.size(), stdout);
        else {
            write_file(out, il);
            if (opt.verbose)
                std::fprintf(stderr, "haze: wrote %s\n", out.c_str());
        }
        return 0;
    }

    fs::path tmp = make_temp_dir();
    fs::path ilpath = tmp / "unit.ssa";
    fs::path asmpath = tmp / "unit.s";
    write_file(ilpath, il);

    if (qbe_compile_file(ilpath.string().c_str(), asmpath.string().c_str(), target.c_str()) != 0)
        throw std::runtime_error("UQBE failed to compile the generated IL");

    if (target.rfind("amd64", 0) == 0)
        peephole_amd64(asmpath);

    if (opt.emit_asm) {
        std::string out = opt.output.empty() ? default_output(opt.input, ".s") : opt.output;
        if (out == "-")
            std::fputs(read_file(asmpath).c_str(), stdout);
        else
            fs::copy_file(asmpath, out, fs::copy_options::overwrite_existing);
        if (opt.keep)
            std::fprintf(stderr, "haze: kept %s\n", tmp.string().c_str());
        else
            fs::remove_all(tmp);
        return 0;
    }

    std::string cc = find_cc(opt);
    std::string runtime = find_runtime(opt, exe_dir, tmp);

    if (opt.emit_obj) {
        std::string out = opt.output.empty() ? default_output(opt.input, ".o") : opt.output;
        std::vector<std::string> cmd = {cc, "-c"};
        cmd.insert(cmd.end(), opt.cc_flags.begin(), opt.cc_flags.end());
        cmd.push_back(asmpath.string());
        cmd.push_back("-o");
        cmd.push_back(out);
        int rc = run_tool(cmd, opt.verbose);
        if (rc != 0)
            throw std::runtime_error("assembler failed");
        if (opt.keep)
            std::fprintf(stderr, "haze: kept %s\n", tmp.string().c_str());
        else
            fs::remove_all(tmp);
        return 0;
    }

    std::string out = opt.output;
    if (out.empty()) {
        out = default_output(opt.input, "");
#if defined(_WIN32)
        if (fs::path(out).extension().empty())
            out += ".exe";
#endif
    }

    bool apple_target = target == "amd64_apple" || target == "arm64_apple";

    std::vector<std::string> cmd = {cc};
#if !defined(_WIN32)
    if (!opt.dynamic && !apple_target)
        cmd.push_back("-static");
    cmd.push_back("-pthread");
#endif
    cmd.insert(cmd.end(), opt.cc_flags.begin(), opt.cc_flags.end());
    cmd.push_back(asmpath.string());
    cmd.push_back(runtime);
    for (auto& dir : opt.link_dirs)
        cmd.push_back("-L" + dir);
    for (auto& lib : opt.link_libs)
        cmd.push_back("-l" + lib);
#if defined(_WIN32)
    std::string cc_base = fs::path(cc).filename().string();
    if (cc_base.find("clang") != std::string::npos || cc_base.find("gcc") != std::string::npos) {
        cmd.push_back("-lkernel32");
        cmd.push_back("-ladvapi32");
        cmd.push_back("-lbcrypt");
    }
#else
    cmd.push_back("-lm");
#endif
    cmd.push_back("-o");
    cmd.push_back(out);
    int rc = run_tool(cmd, opt.verbose);
    if (rc != 0)
        throw std::runtime_error("linker failed");

    if (opt.keep)
        std::fprintf(stderr, "haze: kept %s\n", tmp.string().c_str());
    else
        fs::remove_all(tmp);

    if (opt.run) {
        std::string runpath = out;
#if !defined(_WIN32)
        if (runpath.find('/') == std::string::npos)
            runpath = "./" + runpath;
#endif
        return run_tool({runpath}, opt.verbose);
    }
    return 0;
}

// Runs the project's build script and merges the values it defines via
// std/build::define into the compile-time define table. Command-line defines
// take precedence over values produced by the script.
void run_build_script(Options& opt, const haze::Manifest& manifest, const fs::path& root,
                      const std::string& target, const fs::path& exe_dir) {
    fs::path script(manifest.build.automation);
    if (script.is_relative())
        script = root / script;
    std::error_code ec;
    if (!fs::is_regular_file(script, ec))
        throw std::runtime_error("build script not found: " + script.string());

    fs::path tmp = make_temp_dir();
    fs::path defs_path = fs::absolute(tmp / "defines.bin", ec);
    if (ec)
        defs_path = tmp / "defines.bin";
    {
        std::ofstream create(defs_path, std::ios::binary);
        if (!create)
            throw std::runtime_error("cannot create '" + defs_path.string() + "'");
    }

    // Build scripts run from the project root so relative commands and paths
    // behave the same no matter which directory haze was invoked from.
    struct CwdGuard {
        fs::path previous;
        bool active = false;
        ~CwdGuard() {
            if (active) {
                std::error_code restore_ec;
                fs::current_path(previous, restore_ec);
            }
        }
    } cwd;
    cwd.previous = fs::current_path(ec);
    if (!ec) {
        fs::current_path(root, ec);
        cwd.active = !ec;
    }

    haze::Program program;

    Options script_opt = opt;
    script_opt.run = true;
    script_opt.emit_il = false;
    script_opt.emit_asm = false;
    script_opt.emit_obj = false;
    script_opt.syntax_check = false;
    script_opt.input = script.string();
    script_opt.output = (tmp / "build-script").string();
#if defined(_WIN32)
    script_opt.output += ".exe";
#endif

    int rc = 0;
    std::string script_source;
    try {
        script_source = read_file(script);
        program = haze::load_program(script.string());
        program.release = opt.release;
        program.critic = opt.critic;
        program.strict = opt.strict;
        program.immix_real = opt.immix_real;
        program.defines = opt.defines;
        program.defines.emplace_back("HAZE_BUILD_DEFINES", defs_path.string());
        haze::check_program(program);
        print_warnings(script.string(), program);
        rc = compile_program(program, script_opt, script, target, exe_dir);
    } catch (const haze::Error& e) {
        std::fputs(haze::format_source_error(script.string(), script_source, e,
                                             haze::color_enabled(stderr))
                       .c_str(),
                   stderr);
        fs::remove_all(tmp, ec);
        throw std::runtime_error("build script failed");
    }
    if (rc != 0) {
        fs::remove_all(tmp, ec);
        throw std::runtime_error("build script failed with exit code " + std::to_string(rc) + ": " +
                                 script.string());
    }

    std::string data = read_file(defs_path);
    std::vector<std::pair<std::string, std::string>> script_defines;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t sep = data.find('\0', pos);
        if (sep == std::string::npos)
            break;
        std::string name = data.substr(pos, sep - pos);
        pos = sep + 1;
        sep = data.find('\0', pos);
        if (sep == std::string::npos)
            break;
        std::string value = data.substr(pos, sep - pos);
        pos = sep + 1;
        if (!name.empty() && name != "HAZE_BUILD_DEFINES")
            script_defines.emplace_back(std::move(name), std::move(value));
    }
    fs::remove_all(tmp, ec);

    std::vector<std::pair<std::string, std::string>> merged = std::move(script_defines);
    merged.insert(merged.end(), opt.defines.begin(), opt.defines.end());
    opt.defines = std::move(merged);
}

int run_tool_capture(const std::vector<std::string>& argv, const fs::path& out_path,
                     const fs::path& err_path, bool verbose, bool test_color) {
    std::ostringstream cmd;
#if defined(_WIN32)
    if (test_color)
        cmd << "set \"HAZE_TEST_COLOR=1\" && ";
#else
    if (test_color)
        cmd << "HAZE_TEST_COLOR=1 ";
#endif
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
    cmd << " > " << shell_quote(out_path.string()) << " 2> " << shell_quote(err_path.string());
    if (verbose)
        std::fprintf(stderr, "+ %s\n", cmd.str().c_str());
    int rc = std::system(cmd.str().c_str());
#if defined(_WIN32)
    return rc;
#else
    if (rc == -1)
        return 1;
    if (WIFEXITED(rc))
        return WEXITSTATUS(rc);
    return 1;
#endif
}

std::string filter_test_output(const std::string& text, size_t& tests, size_t& tested_files) {
    std::istringstream in(text);
    std::string line;
    std::string filtered;
    while (std::getline(in, line)) {
        unsigned long long count = 0;
        unsigned long long files = 0;
        if (std::sscanf(line.c_str(), "%llu test(s) passed in %llu file(s)", &count, &files) == 2 ||
            std::sscanf(line.c_str(),
                        "%*u file(s) failed with errors, %llu test(s) in %llu file(s)", &count,
                        &files) == 2) {
            tests += static_cast<size_t>(count);
            tested_files += static_cast<size_t>(files);
            continue;
        }
        if (line.find("no tests found in") != std::string::npos)
            continue;
        filtered += line;
        filtered += '\n';
    }
    return filtered;
}

int run_tests_parallel(const std::vector<fs::path>& files, const Options& opt,
                       const std::string& path, const char* argv0) {
    bool test_color = haze::color_enabled(stdout);
    std::string self = argv0;
    std::error_code ec;
    fs::path self_path(argv0);
    if (self_path.has_parent_path() || fs::exists(self_path, ec)) {
        fs::path absolute = fs::absolute(self_path, ec);
        if (!ec)
            self = absolute.string();
    }

    fs::path tmp = make_temp_dir();
    struct ChildResult {
        fs::path out;
        fs::path err;
        int rc = 1;
    };
    std::vector<ChildResult> results(files.size());
    std::atomic<size_t> next{0};

    unsigned hardware = std::thread::hardware_concurrency();
    if (hardware == 0)
        hardware = 4;
    size_t workers = std::min<size_t>(files.size(), hardware);
    workers = std::max<size_t>(1, workers);

    auto worker = [&]() {
        for (;;) {
            size_t index = next.fetch_add(1);
            if (index >= files.size())
                break;
            ChildResult& result = results[index];
            result.out = tmp / ("out-" + std::to_string(index) + ".log");
            result.err = tmp / ("err-" + std::to_string(index) + ".log");
            std::vector<std::string> args = {self, "test", files[index].string()};
            if (!opt.target.empty())
                args.push_back("-target:" + opt.target);
            if (!opt.cc.empty())
                args.push_back("-cc:" + opt.cc);
            if (!opt.runtime.empty())
                args.push_back("-runtime:" + opt.runtime);
            if (opt.release)
                args.push_back("-release");
            if (opt.critic)
                args.push_back("-critic");
            if (opt.strict)
                args.push_back("-strict");
            args.push_back(opt.immix_real ? "-immix:real" : "-immix:ms");
            if (opt.dynamic)
                args.push_back("-d");
            if (opt.keep)
                args.push_back("-keep");
            for (auto& dir : opt.link_dirs)
                args.push_back("-L:" + dir);
            for (auto& lib : opt.link_libs)
                args.push_back("-l:" + lib);
            for (auto& define : opt.defines)
                args.push_back("-D:" + define.first + "=" + define.second);
            result.rc = run_tool_capture(args, result.out, result.err, opt.verbose, test_color);
        }
    };

    std::vector<std::thread> threads;
    for (size_t i = 0; i < workers; i++)
        threads.emplace_back(worker);
    for (auto& thread : threads)
        thread.join();

    size_t tests = 0;
    size_t tested_files = 0;
    int failures = 0;
    for (size_t i = 0; i < files.size(); i++) {
        std::string out = read_file(results[i].out);
        std::string err = read_file(results[i].err);
        std::string filtered_out = filter_test_output(out, tests, tested_files);
        std::string filtered_err = filter_test_output(err, tests, tested_files);
        if (!filtered_out.empty())
            std::fwrite(filtered_out.data(), 1, filtered_out.size(), stdout);
        if (!filtered_err.empty())
            std::fwrite(filtered_err.data(), 1, filtered_err.size(), stderr);
        if (results[i].rc != 0) {
            bool no_tests = err.find("no tests found") != std::string::npos;
            bool hard_error = err.find("error:") != std::string::npos ||
                              err.find("tests failed") != std::string::npos;
            if (!(no_tests && !hard_error)) {
                if (out.empty() && err.empty())
                    std::fprintf(stderr, "haze: %s: failed to run\n", files[i].string().c_str());
                failures++;
            }
        }
    }
    fs::remove_all(tmp, ec);

    if (tested_files == 0) {
        std::fprintf(stderr, "haze: no tests found in %s\n", path.c_str());
        return 1;
    }
    if (failures) {
        std::fprintf(stderr, "%d file(s) failed with errors, %zu test(s) in %zu file(s)\n",
                     failures, tests, tested_files);
        return 1;
    }
    std::printf("%zu test(s) passed in %zu file(s)\n", tests, tested_files);
    return 0;
}

int run_test_path(const std::string& path, Options opt, const char* argv0) {
    fs::path root(path);
    if (!fs::exists(root))
        throw std::runtime_error("path not found: " + path);

    std::vector<fs::path> files;
    if (fs::is_regular_file(root)) {
        if (lower(root.extension().string()) != ".hz")
            throw std::runtime_error("haze test expects a .hz file or directory");
        files.push_back(root);
    } else if (fs::is_directory(root)) {
        std::error_code ec;
        for (fs::recursive_directory_iterator
                 it(root, fs::directory_options::skip_permission_denied, ec),
             end;
             it != end; it.increment(ec)) {
            if (ec)
                break;
            if (!it->is_regular_file())
                continue;
            if (lower(it->path().extension().string()) == ".hz")
                files.push_back(it->path());
        }
    } else {
        throw std::runtime_error("haze test expects a .hz file or directory");
    }
    std::sort(files.begin(), files.end());

    std::string target =
        opt.target.empty() ? qbe_default_target() : haze::canonical_target(opt.target);
    if (!qbe_target_supported(target.c_str()))
        throw std::runtime_error("unknown target '" + target +
                                 "'; supported: " + qbe_target_list());

    haze::set_compile_target(haze::target_for_qbe(target));
    fs::path exe_dir = executable_dir(argv0);
    fs::path stdlib_root = exe_dir / "hazelib";

    std::error_code ec;
    fs::path probe = fs::is_directory(root, ec) ? root : root.parent_path();
    fs::path probe_abs = fs::weakly_canonical(fs::absolute(probe, ec), ec);
    if (!ec) {
        for (fs::path p = probe_abs; !p.empty(); p = p.parent_path()) {
            if (p.filename() == "hazelib") {
                stdlib_root = p;
                break;
            }
            if (p == p.parent_path())
                break;
        }
    }
    haze::set_stdlib_root(stdlib_root.string());
    apply_project_root(probe);

    if (opt.parallel && files.size() > 1)
        return run_tests_parallel(files, opt, path, argv0);

    size_t tests = 0;
    size_t tested_files = 0;
    int failures = 0;
    for (auto& file : files) {
        std::string source;
        try {
            source = read_file(file);
            haze::Program program = haze::load_program(file.string());
            program.release = opt.release;
            program.critic = opt.critic;
            program.strict = opt.strict;
            program.immix_real = opt.immix_real;
            program.defines = opt.defines;
            if (program.tests.empty())
                continue;

            size_t count = prepare_test_program(program);
            haze::check_program(program);
            print_warnings(file.string(), program);

            Options run_opt = opt;
            run_opt.run = true;
            run_opt.emit_il = false;
            run_opt.emit_asm = false;
            run_opt.emit_obj = false;
            fs::path tmp = make_temp_dir();
            run_opt.output = (tmp / "test").string();
            int rc = compile_program(program, run_opt, file, target, exe_dir);
            if (!run_opt.keep)
                fs::remove_all(tmp);
            if (rc != 0) {
                std::fprintf(stderr, "haze: %s: tests failed\n", file.string().c_str());
                failures++;
            }
            tests += count;
            tested_files++;
        } catch (const haze::Error& e) {
            std::fprintf(stderr, "%s\n", format_error(file.string(), source, e).c_str());
            failures++;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "haze: %s: %s\n", file.string().c_str(), e.what());
            failures++;
        }
    }

    if (tested_files == 0) {
        std::fprintf(stderr, "haze: no tests found in %s\n", path.c_str());
        return 1;
    }
    if (failures) {
        std::fprintf(stderr, "%d file(s) failed with errors, %zu test(s) in %zu file(s)\n",
                     failures, tests, tested_files);
        return 1;
    }
    std::printf("%zu test(s) passed in %zu file(s)\n", tests, tested_files);
    return 0;
}

struct ProfileRow {
    std::string name;
    uint64_t calls = 0;
    uint64_t nanos = 0;
};

bool read_profile(const fs::path& path, uint64_t& duration, std::vector<ProfileRow>& rows) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    char magic[8] = {};
    in.read(magic, sizeof(magic));
    if (in.gcount() != static_cast<std::streamsize>(sizeof(magic)))
        return false;
    if (std::memcmp(magic, "HZPROF01", 8) != 0)
        return false;
    uint64_t count = 0;
    in.read(reinterpret_cast<char*>(&duration), sizeof(duration));
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (!in || count > 1000000)
        return false;
    rows.clear();
    rows.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; i++) {
        uint32_t id = 0;
        uint32_t name_len = 0;
        ProfileRow row;
        in.read(reinterpret_cast<char*>(&id), sizeof(id));
        in.read(reinterpret_cast<char*>(&name_len), sizeof(name_len));
        in.read(reinterpret_cast<char*>(&row.calls), sizeof(row.calls));
        in.read(reinterpret_cast<char*>(&row.nanos), sizeof(row.nanos));
        if (!in || name_len > 1024 * 1024)
            return false;
        row.name.resize(name_len);
        if (name_len)
            in.read(&row.name[0], name_len);
        if (!in)
            return false;
        if (row.calls)
            rows.push_back(std::move(row));
    }
    return true;
}

std::string format_duration(uint64_t nanos) {
    char buffer[64];
    if (nanos >= 1000000000ull)
        std::snprintf(buffer, sizeof(buffer), "%.3fs", static_cast<double>(nanos) / 1000000000.0);
    else if (nanos >= 1000000ull)
        std::snprintf(buffer, sizeof(buffer), "%.3fms", static_cast<double>(nanos) / 1000000.0);
    else if (nanos >= 1000ull)
        std::snprintf(buffer, sizeof(buffer), "%.2fus", static_cast<double>(nanos) / 1000.0);
    else
        std::snprintf(buffer, sizeof(buffer), "%lluns", static_cast<unsigned long long>(nanos));
    return buffer;
}

std::string profile_name(const std::string& name) {
    if (name.size() <= 48)
        return name;
    return name.substr(0, 45) + "...";
}

std::string profile_bar(double fraction, int width, bool color) {
    static const char* full = "\xE2\x96\x88";
    static const char* partial[] = {"",
                                    "\xE2\x96\x8F",
                                    "\xE2\x96\x8E",
                                    "\xE2\x96\x8D",
                                    "\xE2\x96\x8C",
                                    "\xE2\x96\x8B",
                                    "\xE2\x96\x8A",
                                    "\xE2\x96\x89"};
    if (fraction < 0.0)
        fraction = 0.0;
    if (fraction > 1.0)
        fraction = 1.0;
    int eighths = static_cast<int>(std::llround(fraction * width * 8.0));
    if (eighths < 0)
        eighths = 0;
    if (eighths > width * 8)
        eighths = width * 8;
    int whole = eighths / 8;
    int part = eighths % 8;
    std::string bar;
    for (int i = 0; i < whole; i++)
        bar += full;
    int cells = whole;
    if (part && whole < width) {
        bar += partial[part];
        cells++;
    }
    for (int i = cells; i < width; i++)
        bar += ' ';
    return paint(bar, "\x1b[36m", color);
}

void print_profile(uint64_t duration, std::vector<ProfileRow>& rows) {
    std::sort(rows.begin(), rows.end(), [](const ProfileRow& a, const ProfileRow& b) {
        if (a.nanos != b.nanos)
            return a.nanos > b.nanos;
        if (a.calls != b.calls)
            return a.calls > b.calls;
        return a.name < b.name;
    });

    bool color = haze::color_enabled(stdout);
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
#endif
    std::printf("haze: program completed in %s\n\n", format_duration(duration).c_str());
    if (rows.empty()) {
        std::puts("haze: no function calls were recorded.");
        return;
    }

    size_t name_width = std::string("Function").size();
    size_t calls_width = std::string("Calls").size();
    size_t total_width = std::string("Total").size();
    size_t average_width = std::string("Average").size();
    std::vector<std::string> names;
    std::vector<std::string> totals;
    std::vector<std::string> averages;
    names.reserve(rows.size());
    totals.reserve(rows.size());
    averages.reserve(rows.size());
    uint64_t longest = 0;
    for (auto& row : rows) {
        names.push_back(profile_name(row.name));
        totals.push_back(format_duration(row.nanos));
        averages.push_back(format_duration(row.calls ? row.nanos / row.calls : 0));
        name_width = std::max(name_width, names.back().size());
        calls_width = std::max(calls_width, std::to_string(row.calls).size());
        total_width = std::max(total_width, totals.back().size());
        average_width = std::max(average_width, averages.back().size());
        longest = std::max(longest, row.nanos);
    }
    name_width = std::min<size_t>(name_width, 48);
    calls_width = std::max<size_t>(calls_width, 7);
    total_width = std::max<size_t>(total_width, 9);
    average_width = std::max<size_t>(average_width, 9);
    const int bar_width = 30;

    std::ostringstream header;
    header << "  " << std::left << std::setw(static_cast<int>(name_width)) << "Function" << "  "
           << std::right << std::setw(static_cast<int>(calls_width)) << "Calls" << "  "
           << std::setw(static_cast<int>(total_width)) << "Total" << "  "
           << std::setw(static_cast<int>(average_width)) << "Average" << "  " << "Time";
    std::string header_line = header.str();
    size_t rule_width = 2 + name_width + 2 + calls_width + 2 + total_width + 2 + average_width + 2 +
                        static_cast<size_t>(bar_width) + 1 + 6;
    std::string rule;
    for (size_t i = 0; i < rule_width; i++)
        rule += "\xE2\x94\x80";
    std::printf("%s\n%s\n", header_line.c_str(), rule.c_str());
    for (size_t i = 0; i < rows.size(); i++) {
        double fraction = longest ? static_cast<double>(rows[i].nanos) / longest : 0.0;
        double percent = fraction * 100.0;
        std::ostringstream line;
        line << "  " << std::left << std::setw(static_cast<int>(name_width)) << names[i] << "  "
             << std::right << std::setw(static_cast<int>(calls_width)) << rows[i].calls << "  "
             << std::setw(static_cast<int>(total_width)) << totals[i] << "  "
             << std::setw(static_cast<int>(average_width)) << averages[i] << "  "
             << profile_bar(fraction, bar_width, color) << " ";
        char percent_text[16];
        std::snprintf(percent_text, sizeof(percent_text), "%5.1f%%", percent);
        line << percent_text;
        std::printf("%s\n", line.str().c_str());
    }
    std::printf("%s\n", rule.c_str());
}

int run_profile(const char* argv0, std::vector<std::string> args) {
    Options opt;
    size_t i = 0;
    while (i < args.size() && !args[i].empty() && args[i][0] == '-') {
        const std::string& a = args[i];
        if (a == "-h") {
            command_help("prof");
            return 0;
        }
        if (a == "-release") {
            opt.release = true;
        } else if (a == "-critic") {
            opt.critic = true;
        } else if (a == "-strict") {
            opt.strict = true;
        } else if (a == "-immix:real") {
            opt.immix_real = true;
        } else if (a == "-immix:ms") {
            opt.immix_real = false;
        } else if (a == "-d") {
            opt.dynamic = true;
        } else if (a == "-keep") {
            opt.keep = true;
        } else if (a == "-verbose") {
            opt.verbose = true;
        } else if (a.rfind("-target:", 0) == 0 && a.size() > 8) {
            opt.target = a.substr(8);
        } else if (a.rfind("-cc:", 0) == 0 && a.size() > 4) {
            opt.cc = a.substr(4);
        } else if (a.rfind("-runtime:", 0) == 0 && a.size() > 9) {
            opt.runtime = a.substr(9);
        } else if (a.rfind("-L:", 0) == 0 && a.size() > 3) {
            opt.link_dirs.push_back(a.substr(3));
        } else if (a.rfind("-l:", 0) == 0 && a.size() > 3) {
            opt.link_libs.push_back(a.substr(3));
        } else if (a.rfind("-D:", 0) == 0 && a.find('=') != std::string::npos) {
            std::string value = a.substr(3);
            size_t eq = value.find('=');
            if (eq != std::string::npos && eq > 0)
                opt.defines.emplace_back(value.substr(0, eq), value.substr(eq + 1));
        } else {
            std::fprintf(stderr, "haze: unknown prof flag '%s' (try 'haze help prof')\n",
                         a.c_str());
            return 2;
        }
        i++;
    }
    if (i >= args.size()) {
        std::fprintf(stderr, "haze: prof expects a .hz source file\n");
        return 2;
    }

    std::string input = args[i++];
    std::vector<std::string> program_args(args.begin() + static_cast<std::ptrdiff_t>(i),
                                          args.end());
    fs::path input_path(input);
    std::string source;
    fs::path tmp;
    try {
        if (!fs::is_regular_file(input_path))
            throw std::runtime_error("input file not found: " + input);
        if (lower(input_path.extension().string()) != ".hz")
            throw std::runtime_error("haze expects a .hz source file");

        fs::path project_root = find_project_root(input_path);
        haze::Manifest manifest;
        bool have_manifest = false;
        if (!project_root.empty()) {
            if (!haze::load_manifest(project_root.string(), manifest))
                return 1;
            have_manifest = true;
            haze::set_project_root(project_root.string());
            apply_build_config(opt, manifest, project_root);
        }

        std::string target =
            opt.target.empty() ? qbe_default_target() : haze::canonical_target(opt.target);
        if (!qbe_target_supported(target.c_str()))
            throw std::runtime_error("unknown target '" + target +
                                     "'; supported: " + qbe_target_list());

        haze::set_compile_target(haze::target_for_qbe(target));
        fs::path exe_dir = executable_dir(argv0);
        haze::set_stdlib_root((exe_dir / "hazelib").string());
        apply_project_root(input_path);

        if (have_manifest && !manifest.build.automation.empty())
            run_build_script(opt, manifest, project_root, target, exe_dir);

        source = read_file(input_path);
        haze::Program program = haze::load_program(input_path.string());
        program.release = opt.release;
        program.critic = opt.critic;
        program.strict = opt.strict;
        program.immix_real = opt.immix_real;
        program.defines = opt.defines;

        tmp = make_temp_dir();
        fs::path profile_path = tmp / "profile.bin";
        fs::path output = tmp / "program";
#if defined(_WIN32)
        output += ".exe";
#endif
        opt.input = input;
        opt.output = output.string();
        program.profile = true;
#if defined(_WIN32)
        std::u8string profile_u8 = fs::absolute(profile_path).u8string();
        program.profile_output.assign(reinterpret_cast<const char*>(profile_u8.data()),
                                      profile_u8.size());
#else
        program.profile_output = fs::absolute(profile_path).string();
#endif

        haze::check_program(program);
        print_warnings(input, program);

        int rc = compile_program(program, opt, input_path, target, exe_dir);
        if (rc != 0) {
            if (!opt.keep)
                fs::remove_all(tmp);
            return rc;
        }

        std::vector<std::string> cmd = {output.string()};
        cmd.insert(cmd.end(), program_args.begin(), program_args.end());
        rc = run_tool(cmd, opt.verbose);

        uint64_t duration = 0;
        std::vector<ProfileRow> rows;
        bool ok = read_profile(profile_path, duration, rows);
        if (!opt.keep)
            fs::remove_all(tmp);
        else
            std::fprintf(stderr, "haze: kept %s\n", tmp.string().c_str());
        if (!ok) {
            std::fprintf(stderr, "haze: profiler did not produce a report\n");
            return rc != 0 ? rc : 1;
        }
        print_profile(duration, rows);
        return rc;
    } catch (const haze::Error& e) {
        if (!tmp.empty() && !opt.keep)
            fs::remove_all(tmp);
        std::fprintf(stderr, "%s\n", format_error(input, source, e).c_str());
        return 1;
    } catch (const std::exception& e) {
        if (!tmp.empty() && !opt.keep)
            fs::remove_all(tmp);
        std::fprintf(stderr, "haze: %s\n", e.what());
        return 1;
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "prof") {
        std::vector<std::string> args;
        for (int i = 2; i < argc; i++)
            args.emplace_back(argv[i]);
        return run_profile(argv[0], std::move(args));
    }

    Options opt;
    std::vector<std::string> positional;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-h") {
            usage(stdout);
            return 0;
        }
        if (a == "-v") {
            std::printf("haze v%s", HAZE_VERSION);
            if (HAZE_VEINS_HASH[0])
                std::printf(" %s", HAZE_VEINS_HASH);
            std::printf(" (uqbe target %s)\n", qbe_default_target());
            return 0;
        }
        if (a == "-S") {
            opt.emit_asm = true;
            continue;
        }
        if (a == "-c") {
            opt.emit_obj = true;
            continue;
        }
        if (a == "-parallel") {
            opt.parallel = true;
            continue;
        }
        if (a == "-d") {
            opt.dynamic = true;
            continue;
        }
        if (a == "-release") {
            opt.release = true;
            continue;
        }
        if (a == "-critic") {
            opt.critic = true;
            continue;
        }
        if (a == "-strict") {
            opt.strict = true;
            continue;
        }
        if (a == "-immix:real") {
            opt.immix_real = true;
            continue;
        }
        if (a == "-immix:ms") {
            opt.immix_real = false;
            continue;
        }
        if (a == "-keep") {
            opt.keep = true;
            continue;
        }
        if (a == "-w") {
            opt.format_write = true;
            continue;
        }
        if (a == "-fcheck") {
            opt.format_check = true;
            continue;
        }
        if (a == "-stdin") {
            opt.format_stdin = true;
            continue;
        }
        if (a == "-md") {
            opt.doc_markdown = true;
            continue;
        }
        if (a == "-adoc") {
            opt.doc_asciidoc = true;
            continue;
        }
        if (a == "-verbose") {
            opt.verbose = true;
            continue;
        }
        if (a == "-o") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "haze: missing value after -o\n");
                return 1;
            }
            opt.output = argv[++i];
            continue;
        }
        if (a == "-target" || a == "-cc" || a == "-runtime" || a == "-l" || a == "-L" ||
            a == "-vcs") {
            std::fprintf(stderr, "haze: flag '%s' requires a value; use %s:<value>\n", a.c_str(),
                         a.c_str());
            return 1;
        }
        if (a.rfind("-o:", 0) == 0) {
            std::string v = a.substr(3);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -o:\n");
                return 1;
            }
            opt.output = v;
            continue;
        }
        if (a.rfind("-target:", 0) == 0) {
            std::string v = a.substr(8);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -target:\n");
                return 1;
            }
            opt.target = v;
            continue;
        }
        if (a.rfind("-cc:", 0) == 0) {
            std::string v = a.substr(4);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -cc:\n");
                return 1;
            }
            opt.cc = v;
            continue;
        }
        if (a.rfind("-vcs:", 0) == 0) {
            std::string v = a.substr(5);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -vcs:\n");
                return 1;
            }
            opt.dependency_vcs = v;
            continue;
        }
        if (a.rfind("-runtime:", 0) == 0) {
            std::string v = a.substr(9);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -runtime:\n");
                return 1;
            }
            opt.runtime = v;
            continue;
        }
        if (a.rfind("-l:", 0) == 0) {
            std::string v = a.substr(3);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -l:\n");
                return 1;
            }
            opt.link_libs.push_back(v);
            continue;
        }
        if (a.rfind("-L:", 0) == 0) {
            std::string v = a.substr(3);
            if (v.empty()) {
                std::fprintf(stderr, "haze: missing value after -L:\n");
                return 1;
            }
            opt.link_dirs.push_back(v);
            continue;
        }
        if (a.rfind("-D:", 0) == 0) {
            std::string v = a.substr(3);
            size_t eq = v.find('=');
            if (eq == std::string::npos) {
                std::fprintf(stderr, "haze: malformed '%s'; expected -D:NAME=value\n", a.c_str());
                return 1;
            }
            std::string name = v.substr(0, eq);
            if (name.empty()) {
                std::fprintf(stderr, "haze: missing name in '%s'; expected -D:NAME=value\n",
                             a.c_str());
                return 1;
            }
            opt.defines.emplace_back(name, v.substr(eq + 1));
            continue;
        }
        if (!a.empty() && a[0] == '-') {
            if (a.size() > 1 && a[1] == '-') {
                std::fprintf(stderr,
                             "haze: GNU-style flag '%s' rejected; use single-dash "
                             "flags such as -target\n",
                             a.c_str());
                return 1;
            }
            std::fprintf(stderr, "haze: unknown flag '%s' (try -h)\n", a.c_str());
            return 1;
        } else {
            positional.push_back(a);
        }
    }

    if (!positional.empty()) {
        const std::string& first = positional.front();
        if (first == "help") {
            if (positional.size() > 2) {
                std::fprintf(stderr, "haze: help expects at most one command name\n");
                return 2;
            }
            return command_help(positional.size() == 2 ? positional[1] : "");
        }
        if (opt.parallel && first != "test") {
            std::fprintf(stderr, "haze: -parallel is only valid with the test command\n");
            return 2;
        }
        if (first == "lsp") {
            if (positional.size() != 1) {
                std::fprintf(stderr, "haze: lsp takes no arguments\n");
                return 2;
            }
            haze::set_stdlib_root((executable_dir(argv[0]) / "hazelib").string());
            haze::run_lsp_server();
            return 0;
        }
        if (first == "fmt") {
            if (opt.format_stdin) {
                if (positional.size() != 1) {
                    std::fprintf(stderr, "haze: fmt -stdin takes no file argument\n");
                    return 2;
                }
                if (opt.format_write) {
                    std::fprintf(stderr, "haze: -w cannot be used with -stdin\n");
                    return 2;
                }
                std::string source;
                char buffer[8192];
                size_t count = 0;
                while ((count = std::fread(buffer, 1, sizeof(buffer), stdin)) > 0)
                    source.append(buffer, count);
                std::string formatted = haze::format_source(source);
                if (opt.format_check) {
                    if (formatted != source) {
                        std::fprintf(stderr, "haze: stdin is not formatted\n");
                        return 1;
                    }
                    return 0;
                }
                std::fwrite(formatted.data(), 1, formatted.size(), stdout);
                return 0;
            }
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: fmt expects one .hz file or directory\n");
                return 2;
            }
            try {
                fs::path root(positional[1]);
                if (!fs::exists(root))
                    throw std::runtime_error("input file not found: " + root.string());

                std::vector<fs::path> files;
                if (fs::is_regular_file(root)) {
                    files.push_back(root);
                } else if (fs::is_directory(root)) {
                    std::error_code ec;
                    for (fs::recursive_directory_iterator
                             it(root, fs::directory_options::skip_permission_denied, ec),
                         end;
                         it != end; it.increment(ec)) {
                        if (ec)
                            break;
                        if (!it->is_regular_file())
                            continue;
                        if (lower(it->path().extension().string()) == ".hz")
                            files.push_back(it->path());
                    }
                    std::sort(files.begin(), files.end());
                } else {
                    throw std::runtime_error("input file not found: " + root.string());
                }

                bool failed = false;
                for (const fs::path& path : files) {
                    std::string source = read_file(path);
                    std::string formatted = haze::format_source(source);
                    if (opt.format_check) {
                        if (formatted != source) {
                            std::fprintf(stderr, "haze: %s is not formatted\n",
                                         path.string().c_str());
                            failed = true;
                        }
                        continue;
                    }
                    if (opt.format_write)
                        write_file(path, formatted);
                    else
                        std::fwrite(formatted.data(), 1, formatted.size(), stdout);
                }
                return failed ? 1 : 0;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "ast") {
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: ast expects one .hz file\n");
                return 2;
            }
            std::string ast_source;
            try {
                fs::path path(positional[1]);
                if (!fs::is_regular_file(path))
                    throw std::runtime_error("input file not found: " + path.string());
                ast_source = read_file(path);
                haze::Program program = haze::parse_program(ast_source);
                std::string tree = haze::format_ast(program);
                std::fwrite(tree.data(), 1, tree.size(), stdout);
                return 0;
            } catch (const haze::Error& e) {
                std::fprintf(stderr, "%s\n", format_error(positional[1], ast_source, e).c_str());
                return 1;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "test") {
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: test expects one .hz file or directory\n");
                return 2;
            }
            try {
                fs::path root;
                if (!load_project_config(opt, fs::path(positional[1]), root))
                    return 1;
                return run_test_path(positional[1], opt, argv[0]);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "about") {
            std::puts("Haze");
            std::puts("Specification and Compiler by Navid Momtahen (C) 2026");
            std::puts("License: GPL-3.0-only");
            std::puts("Docs: https://www.haze-lang.cc/guide/site/index.html");
            std::puts("Source: https://veinsforge.top/navid/haze");
            return 0;
        }
        if (first == "doctor") {
            if (positional.size() != 1) {
                std::fprintf(stderr, "haze: doctor takes no arguments\n");
                return 2;
            }
            return run_doctor(argv[0]);
        }
        if (first == "init") {
            if (positional.size() > 2) {
                std::fprintf(stderr, "haze: init expects at most one project name\n");
                return 2;
            }
            try {
                return haze::project_init(positional.size() == 2 ? positional[1] : "");
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "add") {
            if (positional.size() < 2 || positional.size() > 3) {
                std::fprintf(stderr, "haze: add expects a repository URL\n");
                return 2;
            }
            try {
                std::string name = positional.size() == 3 ? positional[2] : "";
                return haze::project_add(positional[1], opt.dependency_vcs, name);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "remove") {
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: remove expects a dependency name\n");
                return 2;
            }
            try {
                return haze::project_remove(positional[1]);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "restore") {
            if (positional.size() > 2) {
                std::fprintf(stderr, "haze: restore expects at most one dependency name\n");
                return 2;
            }
            try {
                return haze::project_restore(positional.size() == 2 ? positional[1] : "");
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "upgrade") {
            if (positional.size() > 2) {
                std::fprintf(stderr, "haze: upgrade expects at most one dependency name\n");
                return 2;
            }
            try {
                return haze::project_upgrade(positional.size() == 2 ? positional[1] : "");
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "install") {
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: install expects a repository URL or directory\n");
                return 2;
            }
            std::vector<std::string> build_args;
            if (opt.release)
                build_args.push_back("-release");
            if (opt.strict)
                build_args.push_back("-strict");
            if (opt.dynamic)
                build_args.push_back("-d");
            if (!opt.target.empty())
                build_args.push_back("-target:" + opt.target);
            if (!opt.cc.empty())
                build_args.push_back("-cc:" + opt.cc);
            if (!opt.runtime.empty())
                build_args.push_back("-runtime:" + opt.runtime);
            for (auto& dir : opt.link_dirs)
                build_args.push_back("-L:" + dir);
            for (auto& lib : opt.link_libs)
                build_args.push_back("-l:" + lib);
            for (auto& define : opt.defines)
                build_args.push_back("-D:" + define.first + "=" + define.second);
            if (!opt.immix_real)
                build_args.push_back("-immix:ms");
            if (opt.keep)
                build_args.push_back("-keep");
            try {
                return haze::project_install(positional[1], opt.dependency_vcs,
                                             executable_path(argv[0]).string(), build_args,
                                             opt.verbose);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "doc") {
            if (positional.size() != 2) {
                std::fprintf(stderr, "haze: doc expects one .hz file or directory\n");
                return 2;
            }
            if (opt.doc_markdown && opt.doc_asciidoc) {
                std::fprintf(stderr, "haze: -md and -adoc cannot be used together\n");
                return 2;
            }
            haze::DocFormat format = haze::DocFormat::Html;
            if (opt.doc_markdown)
                format = haze::DocFormat::Markdown;
            else if (opt.doc_asciidoc)
                format = haze::DocFormat::AsciiDoc;
            try {
                return haze::generate_docs(positional[1], opt.output, format);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "version") {
            std::printf("haze v%s", HAZE_VERSION);
            if (HAZE_VEINS_HASH[0])
                std::printf(" %s", HAZE_VEINS_HASH);
            std::printf(" (uqbe target %s)\n", qbe_default_target());
            return 0;
        }
        if (first == "ref") {
            if (positional.size() != 1) {
                std::fprintf(stderr, "haze: ref takes no arguments\n");
                return 2;
            }
            try {
                write_file("HAZE_LANGUAGE_REFERENCE.adoc",
                           std::string(haze_embedded_hlr, haze_embedded_hlr_size));
                std::puts("generated HLR in current directory");
                return 0;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "haze: %s\n", e.what());
                return 1;
            }
        }
        if (first == "build" || first == "check" || first == "run" || first == "uqbe" ||
            first == "asm" || first == "compile") {
            if (first == "run")
                opt.run = true;
            if (first == "check")
                opt.syntax_check = true;
            if (first == "uqbe")
                opt.emit_il = true;
            if (first == "asm")
                opt.emit_asm = true;
            positional.erase(positional.begin());
        }
    }

    if (opt.format_stdin) {
        std::fprintf(stderr, "haze: -stdin is only valid with fmt\n");
        return 2;
    }

    fs::path project_root;
    haze::Manifest manifest;
    bool have_manifest = false;
    if (positional.size() <= 1) {
        fs::path probe = positional.empty() ? fs::current_path() : fs::path(positional.front());
        project_root = find_project_root(probe);
        if (!project_root.empty()) {
            if (!haze::load_manifest(project_root.string(), manifest))
                return 1;
            have_manifest = true;
            haze::set_project_root(project_root.string());
            apply_build_config(opt, manifest, project_root);
        }
    }

    if (positional.empty()) {
        if (!have_manifest) {
            usage(stderr);
            return 2;
        }
        std::string entry = manifest.entry;
        if (entry.empty()) {
            for (const char* candidate : {"src/main.hz", "main.hz"}) {
                std::error_code ec;
                if (fs::is_regular_file(project_root / candidate, ec)) {
                    entry = candidate;
                    break;
                }
            }
        }
        if (entry.empty()) {
            std::fprintf(stderr, "haze: no input file given and no entry point configured\n");
            std::fprintf(stderr, "  * hint: add entry = \"src/main.hz\" under [package] in %s\n",
                         (project_root / "haze.toml").string().c_str());
            return 2;
        }
        fs::path entry_path(entry);
        if (entry_path.is_relative())
            entry_path = project_root / entry_path;
        std::error_code ec;
        if (!fs::is_regular_file(entry_path, ec)) {
            haze::Error err(manifest.entry_pos, "entry point not found");
            err.at(manifest.entry_end);
            err.primary("'" + entry + "' does not exist");
            err.hint("create the file or update entry in haze.toml");
            std::fputs(haze::format_source_error(manifest.path, manifest.source, err,
                                                 haze::color_enabled(stderr))
                           .c_str(),
                       stderr);
            return 1;
        }
        positional.push_back(entry_path.string());
    }

    if (positional.size() != 1) {
        usage(stderr);
        return 2;
    }
    opt.input = positional[0];

    std::string source;
    try {
        fs::path input(opt.input);
        if (!fs::is_regular_file(input))
            throw std::runtime_error("input file not found: " + opt.input);
        if (lower(input.extension().string()) != ".hz")
            throw std::runtime_error("haze expects a .hz source file");

        std::string target =
            opt.target.empty() ? qbe_default_target() : haze::canonical_target(opt.target);
        if (!qbe_target_supported(target.c_str()))
            throw std::runtime_error("unknown target '" + target +
                                     "'; supported: " + qbe_target_list());

        haze::set_compile_target(haze::target_for_qbe(target));

        fs::path exe_dir = executable_dir(argv[0]);
        haze::set_stdlib_root((exe_dir / "hazelib").string());
        apply_project_root(input);

        if (have_manifest && !manifest.build.automation.empty() && !opt.syntax_check)
            run_build_script(opt, manifest, project_root, target, exe_dir);

        source = read_file(input);
        haze::Program program = haze::load_program(input.string());
        program.release = opt.release;
        program.critic = opt.critic;
        program.strict = opt.strict;
        program.immix_real = opt.immix_real;
        program.defines = opt.defines;
        haze::check_program(program);
        print_warnings(opt.input, program);
        if (opt.syntax_check)
            return 0;
        return compile_program(program, opt, input, target, exe_dir);
    } catch (const haze::Error& e) {
        std::fprintf(stderr, "%s\n", format_error(opt.input, source, e).c_str());
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "haze: %s\n", e.what());
        return 1;
    }
}
