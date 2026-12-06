#include "haze.h"
#include "haze_version.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace haze {
namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read '" + path.string() + "'");
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void write_file(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    if (!out)
        throw std::runtime_error("cannot write '" + path.string() + "'");
    out << text;
}

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        b++;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        e--;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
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

int run_tool(const std::vector<std::string>& argv, const fs::path& cwd = {}) {
    std::ostringstream cmd;
    if (!cwd.empty()) {
#if defined(_WIN32)
        cmd << "cd /d ";
#else
        cmd << "cd ";
#endif
        cmd << shell_quote(cwd.string()) << " && ";
    }
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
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

std::string run_capture(const std::vector<std::string>& argv, const fs::path& cwd = {}) {
    std::ostringstream cmd;
    if (!cwd.empty()) {
#if defined(_WIN32)
        cmd << "cd /d ";
#else
        cmd << "cd ";
#endif
        cmd << shell_quote(cwd.string()) << " && ";
    }
    for (size_t i = 0; i < argv.size(); i++) {
        if (i)
            cmd << ' ';
        cmd << shell_quote(argv[i]);
    }
#if defined(_WIN32)
    FILE* pipe = _popen(cmd.str().c_str(), "r");
#else
    FILE* pipe = popen(cmd.str().c_str(), "r");
#endif
    if (!pipe)
        return {};
    std::string out;
    char buffer[4096];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0)
        out.append(buffer, n);
#if defined(_WIN32)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    return trim(out);
}

bool command_exists(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path)
        return false;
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
            std::error_code ec;
            fs::path candidate = dir / name;
            if (fs::is_regular_file(candidate, ec))
                return true;
#if defined(_WIN32)
            if (fs::is_regular_file(dir / (name + ".exe"), ec))
                return true;
#endif
        }
        if (end == all.size())
            break;
        start = end + 1;
    }
    return false;
}

std::string sanitize_package_name(const std::string& raw) {
    std::string out;
    bool last_sep = true;
    for (char c : lower(raw)) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(c);
            last_sep = false;
        } else if (!last_sep) {
            out.push_back('_');
            last_sep = true;
        }
    }
    while (!out.empty() && out.back() == '_')
        out.pop_back();
    if (out.empty())
        out = "haze_project";
    if (std::isdigit(static_cast<unsigned char>(out[0])))
        out = "p_" + out;
    return out;
}

std::string strip_comment(const std::string& line) {
    bool in_string = false;
    bool escape = false;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (in_string) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            continue;
        }
        if (c == '#')
            return line.substr(0, i);
    }
    return line;
}

std::string parse_quoted(const std::string& value, size_t& i) {
    if (i >= value.size() || value[i] != '"')
        return {};
    i++;
    std::string out;
    while (i < value.size()) {
        char c = value[i++];
        if (c == '"')
            break;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (i >= value.size())
            break;
        char e = value[i++];
        switch (e) {
        case 'n':
            out.push_back('\n');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case '"':
            out.push_back('"');
            break;
        case '\\':
            out.push_back('\\');
            break;
        default:
            out.push_back(e);
            break;
        }
    }
    return out;
}

std::string quote_string(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    out += "\"";
    return out;
}

std::map<std::string, std::string> parse_inline_table(const std::string& text) {
    std::map<std::string, std::string> out;
    size_t i = 0;
    auto skip = [&]() {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
            i++;
    };
    skip();
    if (i < text.size() && text[i] == '{')
        i++;
    while (i < text.size()) {
        skip();
        if (i >= text.size() || text[i] == '}')
            break;
        if (text[i] == ',') {
            i++;
            continue;
        }
        std::string key;
        if (text[i] == '"') {
            key = parse_quoted(text, i);
        } else {
            size_t start = i;
            while (i < text.size() && text[i] != '=' && text[i] != ',' && text[i] != '}')
                i++;
            key = trim(text.substr(start, i - start));
        }
        skip();
        if (i >= text.size() || text[i] != '=')
            break;
        i++;
        skip();
        std::string value;
        if (i < text.size() && text[i] == '"') {
            value = parse_quoted(text, i);
        } else {
            size_t start = i;
            int depth = 0;
            while (i < text.size()) {
                char c = text[i];
                if (c == '[' || c == '{')
                    depth++;
                else if (c == ']' || c == '}') {
                    if (depth == 0)
                        break;
                    depth--;
                } else if (c == ',' && depth == 0) {
                    break;
                }
                i++;
            }
            value = trim(text.substr(start, i - start));
        }
        if (!key.empty())
            out[key] = value;
        skip();
        if (i < text.size() && text[i] == ',')
            i++;
    }
    return out;
}

struct Dependency {
    std::string name;
    std::string vcs;
    std::string url;
    std::string rev;
};

struct Manifest {
    std::string name;
    std::string version;
    std::string haze;
    std::string license;
    std::vector<Dependency> dependencies;
};

struct LockFile {
    std::vector<Dependency> packages;
};

std::string infer_vcs(const std::string& url) {
    std::string u = lower(url);
    if (u.rfind("veins://", 0) == 0 || u.rfind("vn://", 0) == 0)
        return "vn";
    if (u.rfind("svn://", 0) == 0 || u.rfind("svn+ssh://", 0) == 0 ||
        u.rfind("svn+https://", 0) == 0 || u.find("/svn/") != std::string::npos ||
        u.find("subversion") != std::string::npos || u.find("svn.") != std::string::npos)
        return "svn";
    return "git";
}

std::string dependency_name(const std::string& url) {
    std::string u = url;
    while (!u.empty() && (u.back() == '/' || u.back() == '\\'))
        u.pop_back();
    size_t slash = u.find_last_of("/\\:");
    std::string name = slash == std::string::npos ? u : u.substr(slash + 1);
    if (name.size() > 4 && lower(name.substr(name.size() - 4)) == ".git")
        name = name.substr(0, name.size() - 4);
    return sanitize_package_name(name);
}

Manifest parse_manifest(const std::string& text) {
    Manifest manifest;
    std::string section;
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        std::string line = trim(strip_comment(raw));
        if (line.empty())
            continue;
        if (line.front() == '[') {
            if (line.rfind("[[", 0) == 0)
                section = "";
            else {
                size_t close = line.find(']');
                section = trim(line.substr(1, close == std::string::npos ? std::string::npos
                                                                      : close - 1));
            }
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        if (section == "package") {
            std::string parsed;
            if (!value.empty() && value.front() == '"') {
                size_t i = 0;
                parsed = parse_quoted(value, i);
            } else {
                parsed = value;
            }
            if (key == "name")
                manifest.name = parsed;
            else if (key == "version")
                manifest.version = parsed;
            else if (key == "haze")
                manifest.haze = parsed;
            else if (key == "license")
                manifest.license = parsed;
        } else if (section == "dependencies") {
            Dependency dep;
            dep.name = key;
            if (!value.empty() && value.front() == '{') {
                auto fields = parse_inline_table(value);
                dep.vcs = fields.count("vcs") ? fields["vcs"] : "";
                dep.url = fields.count("url") ? fields["url"] : "";
                dep.rev = fields.count("rev") ? fields["rev"] : "";
            } else if (!value.empty() && value.front() == '"') {
                size_t i = 0;
                dep.url = parse_quoted(value, i);
            } else {
                dep.url = value;
            }
            if (dep.vcs.empty())
                dep.vcs = infer_vcs(dep.url);
            if (!dep.name.empty() && !dep.url.empty())
                manifest.dependencies.push_back(std::move(dep));
        }
    }
    return manifest;
}

LockFile parse_lock(const std::string& text) {
    LockFile lock;
    Dependency current;
    bool in_package = false;
    auto flush = [&]() {
        if (in_package && !current.name.empty() && !current.url.empty())
            lock.packages.push_back(current);
        current = Dependency{};
    };
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw)) {
        std::string line = trim(strip_comment(raw));
        if (line.empty())
            continue;
        if (line == "[[package]]") {
            flush();
            in_package = true;
            continue;
        }
        if (line.front() == '[') {
            flush();
            in_package = false;
            continue;
        }
        if (!in_package)
            continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        std::string parsed;
        if (!value.empty() && value.front() == '"') {
            size_t i = 0;
            parsed = parse_quoted(value, i);
        } else {
            parsed = value;
        }
        if (key == "name")
            current.name = parsed;
        else if (key == "vcs")
            current.vcs = parsed;
        else if (key == "url")
            current.url = parsed;
        else if (key == "rev")
            current.rev = parsed;
    }
    flush();
    return lock;
}

std::string render_lock(const std::vector<Dependency>& deps) {
    std::ostringstream out;
    out << "# This file is generated by haze. Do not edit it by hand.\n";
    out << "version = 1\n";
    for (auto& dep : deps) {
        out << "\n[[package]]\n";
        out << "name = " << quote_string(dep.name) << "\n";
        out << "vcs = " << quote_string(dep.vcs) << "\n";
        out << "url = " << quote_string(dep.url) << "\n";
        out << "rev = " << quote_string(dep.rev) << "\n";
    }
    return out.str();
}

std::string render_dependency(const Dependency& dep) {
    return dep.name + " = { vcs = " + quote_string(dep.vcs) + ", url = " +
           quote_string(dep.url) + " }";
}

std::string add_dependency_to_manifest(const std::string& text, const Dependency& dep) {
    std::istringstream in(text);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line))
        lines.push_back(line);

    size_t deps_header = lines.size();
    for (size_t i = 0; i < lines.size(); i++) {
        if (trim(strip_comment(lines[i])) == "[dependencies]") {
            deps_header = i;
            break;
        }
    }

    if (deps_header == lines.size()) {
        while (!lines.empty() && trim(lines.back()).empty())
            lines.pop_back();
        lines.push_back("");
        lines.push_back("[dependencies]");
        lines.push_back(render_dependency(dep));
    } else {
        size_t section_end = lines.size();
        for (size_t i = deps_header + 1; i < lines.size(); i++) {
            std::string t = trim(strip_comment(lines[i]));
            if (!t.empty() && t.front() == '[') {
                section_end = i;
                break;
            }
        }
        bool replaced = false;
        for (size_t i = deps_header + 1; i < section_end; i++) {
            std::string t = trim(strip_comment(lines[i]));
            size_t eq = t.find('=');
            if (eq == std::string::npos)
                continue;
            if (trim(t.substr(0, eq)) == dep.name) {
                lines[i] = render_dependency(dep);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            size_t insert_at = deps_header + 1;
            for (size_t i = deps_header + 1; i < section_end; i++) {
                if (!trim(strip_comment(lines[i])).empty())
                    insert_at = i + 1;
            }
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at),
                         render_dependency(dep));
        }
    }

    std::ostringstream out;
    for (size_t i = 0; i < lines.size(); i++) {
        out << lines[i];
        if (i + 1 < lines.size())
            out << '\n';
    }
    if (!lines.empty())
        out << '\n';
    return out.str();
}

std::string remove_dependency_from_manifest(const std::string& text, const std::string& name) {
    std::istringstream in(text);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line))
        lines.push_back(line);

    bool in_deps = false;
    std::vector<std::string> kept;
    for (auto& current : lines) {
        std::string t = trim(strip_comment(current));
        if (!t.empty() && t.front() == '[') {
            in_deps = t == "[dependencies]";
            kept.push_back(current);
            continue;
        }
        if (in_deps) {
            size_t eq = t.find('=');
            if (eq != std::string::npos && trim(t.substr(0, eq)) == name)
                continue;
        }
        kept.push_back(current);
    }

    std::ostringstream out;
    for (size_t i = 0; i < kept.size(); i++) {
        out << kept[i];
        if (i + 1 < kept.size())
            out << '\n';
    }
    if (!kept.empty())
        out << '\n';
    return out.str();
}

fs::path find_project_root(const fs::path& start) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::absolute(start, ec), ec);
    if (ec)
        p = fs::absolute(start);
    if (!fs::is_directory(p, ec))
        p = p.parent_path();
    for (;;) {
        if (fs::is_regular_file(p / "haze.toml", ec))
            return p;
        if (p == p.parent_path())
            break;
        p = p.parent_path();
    }
    return {};
}

fs::path require_project_root(const fs::path& start = {}) {
    fs::path root = find_project_root(start.empty() ? fs::current_path() : start);
    if (root.empty())
        throw std::runtime_error("no haze.toml found; run 'haze init' first");
    return root;
}

void write_manifest(const fs::path& root, const Manifest& manifest) {
    std::ostringstream out;
    out << "[package]\n";
    out << "name = " << quote_string(manifest.name) << "\n";
    out << "version = " << quote_string(manifest.version) << "\n";
    out << "haze = " << quote_string(manifest.haze) << "\n";
    out << "license = " << quote_string(manifest.license) << "\n";
    out << "\n[dependencies]\n";
    for (auto& dep : manifest.dependencies)
        out << render_dependency(dep) << "\n";
    write_file(root / "haze.toml", out.str());
}

void write_lock(const fs::path& root, const std::vector<Dependency>& deps) {
    write_file(root / "haze.lock", render_lock(deps));
}

std::vector<Dependency> lock_for_manifest(const fs::path& root, const Manifest& manifest,
                                          const std::map<std::string, Dependency>& revisions) {
    std::vector<Dependency> deps;
    for (auto& source : manifest.dependencies) {
        Dependency dep = source;
        auto it = revisions.find(dep.name);
        if (it != revisions.end())
            dep.rev = it->second.rev;
        deps.push_back(std::move(dep));
    }
    return deps;
}

std::map<std::string, Dependency> read_lock_map(const fs::path& root) {
    std::map<std::string, Dependency> out;
    if (!fs::is_regular_file(root / "haze.lock"))
        return out;
    LockFile lock = parse_lock(read_file(root / "haze.lock"));
    for (auto& dep : lock.packages)
        out[dep.name] = dep;
    return out;
}

std::string current_revision(const Dependency& dep, const fs::path& dir) {
    if (dep.vcs == "git") {
        std::string rev = run_capture({"git", "-C", dir.string(), "rev-parse", "HEAD"});
        if (rev.empty())
            throw std::runtime_error("cannot determine git revision for '" + dep.name + "'");
        return rev;
    }
    if (dep.vcs == "vn") {
        std::string rev = run_capture({"vn", "hash"}, dir);
        if (rev.empty())
            throw std::runtime_error("cannot determine veins revision for '" + dep.name + "'");
        return rev;
    }
    if (dep.vcs == "svn") {
        std::string rev = run_capture({"svn", "info", "--show-item", "revision", dir.string()});
        if (rev.empty()) {
            std::string info = run_capture({"svn", "info", dir.string()});
            std::istringstream in(info);
            std::string line;
            while (std::getline(in, line)) {
                auto at = line.find("Revision:");
                if (at != std::string::npos) {
                    rev = trim(line.substr(at + 9));
                    break;
                }
            }
        }
        if (rev.empty())
            throw std::runtime_error("cannot determine svn revision for '" + dep.name + "'");
        return rev;
    }
    throw std::runtime_error("unsupported vcs '" + dep.vcs + "' for '" + dep.name + "'");
}

void clone_dependency(const fs::path& root, const Dependency& dep) {
    fs::path dest = root / "lib" / dep.name;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        if (fs::is_directory(dest, ec))
            return;
        throw std::runtime_error("dependency path exists and is not a directory: " +
                                 dest.string());
    }
    fs::create_directories(root / "lib", ec);

    int rc = 1;
    if (dep.vcs == "git") {
        if (!command_exists("git"))
            throw std::runtime_error("git is required to add '" + dep.name + "'");
        std::printf("haze: cloning %s (git) into %s\n", dep.url.c_str(),
                    dest.string().c_str());
        rc = run_tool({"git", "clone", dep.url, dest.string()});
    } else if (dep.vcs == "vn") {
        if (!command_exists("vn"))
            throw std::runtime_error("vn is required to add '" + dep.name + "'");
        std::printf("haze: cloning %s (veins) into %s\n", dep.url.c_str(),
                    dest.string().c_str());
        rc = run_tool({"vn", "clone", dep.url, dest.string()});
    } else if (dep.vcs == "svn") {
        if (!command_exists("svn"))
            throw std::runtime_error("svn is required to add '" + dep.name + "'");
        std::printf("haze: checking out %s (svn) into %s\n", dep.url.c_str(),
                    dest.string().c_str());
        rc = run_tool({"svn", "checkout", dep.url, dest.string()});
    } else {
        throw std::runtime_error("unsupported vcs '" + dep.vcs + "'");
    }
    if (rc != 0)
        throw std::runtime_error("failed to fetch dependency '" + dep.name + "'");
}

void checkout_revision(const fs::path& root, const Dependency& dep, const std::string& rev,
                       bool fetch) {
    if (rev.empty())
        return;
    fs::path dir = root / "lib" / dep.name;
    if (!fs::is_directory(dir))
        return;
    if (dep.vcs == "git") {
        if (fetch)
            run_tool({"git", "-C", dir.string(), "fetch", "--all", "--tags"});
        if (run_tool({"git", "-C", dir.string(), "checkout", "--detach", rev}) != 0)
            throw std::runtime_error("cannot check out " + rev + " for '" + dep.name + "'");
    } else if (dep.vcs == "vn") {
        if (fetch)
            run_tool({"vn", "fetch"}, dir);
        if (run_tool({"vn", "co", rev}, dir) != 0)
            throw std::runtime_error("cannot check out " + rev + " for '" + dep.name + "'");
    } else if (dep.vcs == "svn") {
        if (run_tool({"svn", "update", "-r", rev, dir.string()}) != 0)
            throw std::runtime_error("cannot update to revision " + rev + " for '" + dep.name +
                                     "'");
    }
}

void update_dependency(const fs::path& root, const Dependency& dep) {
    fs::path dir = root / "lib" / dep.name;
    clone_dependency(root, dep);
    int rc = 0;
    if (dep.vcs == "git")
        rc = run_tool({"git", "-C", dir.string(), "pull", "--ff-only"});
    else if (dep.vcs == "vn")
        rc = run_tool({"vn", "pull"}, dir);
    else if (dep.vcs == "svn")
        rc = run_tool({"svn", "update", dir.string()});
    else
        throw std::runtime_error("unsupported vcs '" + dep.vcs + "'");
    if (rc != 0)
        throw std::runtime_error("failed to update dependency '" + dep.name + "'");
}

std::string vcs_command(const std::string& vcs) {
    if (vcs == "git")
        return "git";
    if (vcs == "vn")
        return "vn";
    if (vcs == "svn")
        return "svn";
    return {};
}

} // namespace

int project_init(const std::string& name) {
    std::error_code ec;
    fs::path target = name.empty() ? fs::current_path() : fs::path(name);
    fs::path root = name.empty() ? target : fs::absolute(target, ec);
    if (!name.empty()) {
        if (fs::exists(root, ec) && !fs::is_directory(root, ec))
            throw std::runtime_error("'" + name + "' already exists and is not a directory");
        fs::create_directories(root, ec);
    }
    if (fs::is_regular_file(root / "haze.toml", ec))
        throw std::runtime_error("a haze project already exists at " + root.string());

    fs::create_directories(root / "src", ec);
    std::string pkg = sanitize_package_name(root.filename().string());
    if (pkg == "haze_project" && !name.empty())
        pkg = sanitize_package_name(name);

    Manifest manifest;
    manifest.name = pkg;
    manifest.version = "0.1.0";
    manifest.haze = HAZE_VERSION;
    manifest.license = "GPL-3.0-only";
    write_manifest(root, manifest);

    std::ostringstream main;
    main << "fn main() {\n";
    main << "    print(\"Hello from " << pkg << "!\")\n";
    main << "}\n";
    write_file(root / "src" / "main.hz", main.str());

    std::printf("haze: created project '%s' in %s\n", pkg.c_str(), root.string().c_str());
    return 0;
}

int project_add(const std::string& url, const std::string& vcs_name, const std::string& name) {
    if (url.empty())
        throw std::runtime_error("haze add expects a repository URL");
    fs::path root = require_project_root();
    Dependency dep;
    dep.name = name.empty() ? dependency_name(url) : sanitize_package_name(name);
    dep.vcs = vcs_name.empty() ? infer_vcs(url) : lower(vcs_name);
    dep.url = url;
    if (vcs_command(dep.vcs).empty())
        throw std::runtime_error("unknown vcs '" + dep.vcs + "' (expected git, vn, or svn)");

    if (fs::exists(root / "lib" / dep.name))
        throw std::runtime_error("dependency '" + dep.name + "' already exists in ./lib");

    clone_dependency(root, dep);
    dep.rev = current_revision(dep, root / "lib" / dep.name);

    Manifest manifest = parse_manifest(read_file(root / "haze.toml"));
    bool replaced = false;
    for (auto& existing : manifest.dependencies) {
        if (existing.name == dep.name) {
            existing = dep;
            replaced = true;
        }
    }
    if (!replaced)
        manifest.dependencies.push_back(dep);

    std::string updated = add_dependency_to_manifest(read_file(root / "haze.toml"), dep);
    write_file(root / "haze.toml", updated);

    auto revisions = read_lock_map(root);
    revisions[dep.name] = dep;
    write_lock(root, lock_for_manifest(root, manifest, revisions));

    std::printf("haze: added %s (%s) at %s\n", dep.name.c_str(), dep.vcs.c_str(),
                dep.rev.c_str());
    return 0;
}

int project_remove(const std::string& name) {
    if (name.empty())
        throw std::runtime_error("haze remove expects a dependency name");
    fs::path root = require_project_root();
    Manifest manifest = parse_manifest(read_file(root / "haze.toml"));
    bool found = false;
    std::vector<Dependency> kept;
    for (auto& dep : manifest.dependencies) {
        if (dep.name == name) {
            found = true;
            continue;
        }
        kept.push_back(dep);
    }
    if (!found)
        throw std::runtime_error("dependency '" + name + "' is not in haze.toml");

    manifest.dependencies = kept;
    write_file(root / "haze.toml",
               remove_dependency_from_manifest(read_file(root / "haze.toml"), name));

    auto revisions = read_lock_map(root);
    revisions.erase(name);
    write_lock(root, lock_for_manifest(root, manifest, revisions));

    std::error_code ec;
    fs::remove_all(root / "lib" / name, ec);
    std::printf("haze: removed dependency '%s'\n", name.c_str());
    return 0;
}

int project_restore(const std::string& name) {
    fs::path root = require_project_root();
    if (!fs::is_regular_file(root / "haze.lock")) {
        std::printf("haze: no haze.lock; resolving dependencies from haze.toml\n");
        return project_upgrade(name);
    }
    LockFile lock = parse_lock(read_file(root / "haze.lock"));
    if (lock.packages.empty()) {
        std::printf("haze: haze.lock contains no dependencies\n");
        return 0;
    }
    bool matched = false;
    for (auto& dep : lock.packages) {
        if (!name.empty() && dep.name != name)
            continue;
        matched = true;
        bool present = fs::is_directory(root / "lib" / dep.name);
        if (!present)
            clone_dependency(root, dep);
        checkout_revision(root, dep, dep.rev, true);
        std::printf("haze: restored %s at %s\n", dep.name.c_str(), dep.rev.c_str());
    }
    if (!name.empty() && !matched)
        throw std::runtime_error("dependency '" + name + "' is not in haze.lock");
    return 0;
}

int project_upgrade(const std::string& name) {
    fs::path root = require_project_root();
    Manifest manifest = parse_manifest(read_file(root / "haze.toml"));
    if (manifest.dependencies.empty()) {
        std::printf("haze: no dependencies to upgrade\n");
        return 0;
    }
    auto revisions = read_lock_map(root);
    bool matched = name.empty();
    for (auto& base : manifest.dependencies) {
        if (!name.empty() && base.name != name)
            continue;
        matched = true;
        Dependency dep = base;
        auto existing = revisions.find(dep.name);
        if (existing != revisions.end()) {
            if (!dep.vcs.empty() && !existing->second.vcs.empty())
                dep.vcs = existing->second.vcs;
            if (dep.url.empty())
                dep.url = existing->second.url;
        }
        update_dependency(root, dep);
        dep.rev = current_revision(dep, root / "lib" / dep.name);
        revisions[dep.name] = dep;
        std::printf("haze: upgraded %s to %s\n", dep.name.c_str(), dep.rev.c_str());
    }
    if (!matched)
        throw std::runtime_error("dependency '" + name + "' is not in haze.toml");
    write_lock(root, lock_for_manifest(root, manifest, revisions));
    return 0;
}

} // namespace haze
