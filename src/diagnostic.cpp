#include "haze.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace haze {
namespace {

std::string paint(const std::string& text, const char* code, bool color) {
    if (!color || !code)
        return text;
    return std::string(code) + text + "\x1b[0m";
}

std::vector<std::string> split_lines(const std::string& source) {
    std::vector<std::string> lines;
    std::string current;
    for (char c : source) {
        if (c == '\n') {
            if (!current.empty() && current.back() == '\r')
                current.pop_back();
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        if (current.back() == '\r')
            current.pop_back();
        lines.push_back(current);
    }
    return lines;
}

std::string expand_tabs(const std::string& line) {
    std::string out;
    for (char c : line) {
        if (c == '\t')
            out += "    ";
        else
            out.push_back(c);
    }
    return out;
}

int display_col(const std::string& line, int col) {
    if (col < 1)
        col = 1;
    int display = 0;
    int index = 0;
    for (char c : line) {
        if (index >= col - 1)
            break;
        display += c == '\t' ? 4 : 1;
        index++;
    }
    return display;
}

std::pair<int, int> infer_label_span(const std::string& line, int start, int end) {
    if (end > start)
        return {start, end};
    if (start < 1)
        start = 1;
    size_t index = static_cast<size_t>(start - 1);
    if (index >= line.size())
        return {start, start + 1};
    auto is_ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    if (is_ident(line[index])) {
        size_t begin = index;
        while (begin > 0 && is_ident(line[begin - 1]))
            begin--;
        size_t finish = index + 1;
        while (finish < line.size() && is_ident(line[finish]))
            finish++;
        return {static_cast<int>(begin) + 1, static_cast<int>(finish) + 1};
    }
    if (line[index] == '"') {
        size_t finish = index + 1;
        while (finish < line.size()) {
            if (line[finish] == '\\') {
                finish += 2;
                continue;
            }
            if (line[finish] == '"') {
                finish++;
                break;
            }
            finish++;
        }
        return {start, static_cast<int>(finish) + 1};
    }
    auto is_op = [](char c) { return std::strchr("+-*/%=<>!&|^~?", c) != nullptr; };
    if (is_op(line[index])) {
        size_t finish = index + 1;
        while (finish < line.size() && is_op(line[finish]))
            finish++;
        return {start, static_cast<int>(finish) + 1};
    }
    return {start, start + 1};
}

} // namespace

std::string format_source_error(const std::string& file, const std::string& source, const Error& e,
                                bool color) {
    const char* kRed = "\x1b[1;31m";
    const char* kRedDim = "\x1b[31m";
    const char* kCyanLight = "\x1b[96m";
    const char* kCyanDark = "\x1b[36m";
    const char* kDim = "\x1b[2m";

    std::ostringstream out;
    out << paint("error:", kRed, color) << ' ' << e.what() << '\n';

    std::vector<std::string> lines = split_lines(source);
    if (lines.empty() || e.pos.line < 1 || e.pos.line > static_cast<int>(lines.size())) {
        out << "  --> " << file << ':' << e.pos.line << ':' << e.pos.col << '\n';
        for (auto& note : e.notes)
            out << "  " << paint("* note: ", kCyanLight, color) << note << '\n';
        for (auto& hint : e.hints)
            out << "  " << paint("* hint: ", kCyanDark, color) << hint << '\n';
        for (auto& extra : e.extra)
            if (extra)
                out << '\n' << format_source_error(file, source, *extra, color);
        return out.str();
    }

    struct RenderLabel {
        int line = 1;
        int start = 1;
        int end = 2;
        std::string message;
        bool primary = false;
    };
    std::vector<RenderLabel> labels;

    auto add_label = [&](Pos pos, Pos end, const std::string& message, bool primary) {
        if (pos.line < 1 || pos.line > static_cast<int>(lines.size()))
            return;
        RenderLabel label;
        label.line = pos.line;
        if (end.line == pos.line && end.col > pos.col) {
            label.start = pos.col;
            label.end = end.col;
        } else {
            auto span =
                infer_label_span(lines[static_cast<size_t>(pos.line - 1)], pos.col, pos.col);
            label.start = span.first;
            label.end = span.second;
        }
        label.message = message;
        label.primary = primary;
        labels.push_back(std::move(label));
    };

    add_label(e.pos, e.end, e.primary_message, true);
    for (auto& label : e.labels)
        add_label(label.pos, label.end, label.message, false);

    std::stable_sort(labels.begin(), labels.end(), [](const RenderLabel& a, const RenderLabel& b) {
        if (a.line != b.line)
            return a.line < b.line;
        if (a.primary != b.primary)
            return a.primary;
        return a.start < b.start;
    });

    std::vector<int> line_numbers;
    for (auto& label : labels) {
        bool seen = false;
        for (int n : line_numbers)
            if (n == label.line)
                seen = true;
        if (!seen)
            line_numbers.push_back(label.line);
    }
    std::sort(line_numbers.begin(), line_numbers.end());

    int max_line = line_numbers.empty() ? e.pos.line : line_numbers.back();
    int width = static_cast<int>(std::to_string(max_line).size());
    std::string gutter(static_cast<size_t>(width), ' ');

    out << gutter << "--> " << file << ':' << e.pos.line << ':' << e.pos.col << '\n';
    out << gutter << paint(" |", kDim, color) << '\n';

    int previous_line = -1;
    for (size_t group = 0; group < line_numbers.size(); group++) {
        int line_no = line_numbers[group];
        if (group > 0 && line_no > previous_line + 1)
            out << paint("...", kDim, color) << '\n';
        const std::string& raw = lines[static_cast<size_t>(line_no - 1)];
        std::string expanded = expand_tabs(raw);
        std::string number = std::to_string(line_no);
        out << paint(std::string(static_cast<size_t>(width - number.size()), ' ') + number, kDim,
                     color)
            << paint(" | ", kDim, color) << expanded << '\n';

        for (auto& label : labels) {
            if (label.line != line_no)
                continue;
            int start = display_col(raw, label.start);
            int end = display_col(raw, label.end);
            if (end <= start)
                end = start + 1;
            int last = static_cast<int>(expanded.size());
            if (start > last)
                start = last;
            if (end > last + 1)
                end = last + 1;
            std::string marker(static_cast<size_t>(end - start), label.primary ? '^' : '-');
            out << gutter << paint(" | ", kDim, color)
                << std::string(static_cast<size_t>(start), ' ')
                << paint(marker, label.primary ? kRed : kRedDim, color);
            if (!label.message.empty())
                out << ' ' << paint(label.message, label.primary ? kRed : kRedDim, color);
            out << '\n';
        }
        previous_line = line_no;
    }

    if (!e.notes.empty() || !e.hints.empty())
        out << gutter << paint(" |", kDim, color) << '\n';
    for (auto& note : e.notes)
        out << gutter << ' ' << paint("* note: ", kCyanLight, color) << note << '\n';
    for (auto& hint : e.hints)
        out << gutter << ' ' << paint("* hint: ", kCyanDark, color) << hint << '\n';
    for (auto& extra : e.extra)
        if (extra)
            out << '\n' << format_source_error(file, source, *extra, color);
    return out.str();
}

} // namespace haze
