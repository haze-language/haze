#include "haze.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winreg.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace haze {
namespace {

namespace fs = std::filesystem;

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

int run_tool(const std::vector<std::string>& argv, const fs::path& cwd, bool verbose) {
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

bool command_exists(const std::string& name) {
    const char* path = std::getenv("PATH");
    if (!path)
        return false;
#if defined(_WIN32)
    const char sep = ';';
#else
    const char sep = ':';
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
            if (fs::is_regular_file(dir / name, ec))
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

std::string home_directory() {
#if defined(_WIN32)
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile)
        return profile;
    if (const char* drive = std::getenv("HOMEDRIVE"); drive && *drive) {
        if (const char* path = std::getenv("HOMEPATH"); path && *path)
            return std::string(drive) + path;
    }
#endif
    if (const char* home = std::getenv("HOME"); home && *home)
        return home;
    return {};
}

fs::path haze_home() {
    if (const char* env = std::getenv("HAZE_HOME"); env && *env)
        return fs::path(env);
    std::string home = home_directory();
    if (home.empty())
        throw std::runtime_error("cannot determine the home directory; set HAZE_HOME");
    return fs::path(home) / ".haze";
}

fs::path binary_directory() {
    if (const char* env = std::getenv("HAZE_BIN_DIR"); env && *env)
        return fs::path(env);
    return haze_home() / "bin";
}

fs::path source_directory() {
    if (const char* env = std::getenv("HAZE_SRC_DIR"); env && *env)
        return fs::path(env);
    return haze_home() / "src";
}

std::string sanitize_binary_name(const std::string& raw) {
    std::string out;
    bool last_sep = true;
    for (char c : raw) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') {
            out.push_back(c);
            last_sep = c == '.';
        } else if (!last_sep) {
            out.push_back('_');
            last_sep = true;
        }
    }
    while (!out.empty() && (out.back() == '.' || out.back() == '_' || out.back() == '-'))
        out.pop_back();
    while (!out.empty() && (out.front() == '.' || out.front() == '_' || out.front() == '-'))
        out.erase(out.begin());
    if (out.empty())
        out = "haze_program";
    return out;
}

#if defined(_WIN32)

bool windows_path_has(const std::string& all, const std::string& dir) {
    std::string target = lower(dir);
    while (!target.empty() && (target.back() == '\\' || target.back() == '/'))
        target.pop_back();
    size_t start = 0;
    while (start <= all.size()) {
        size_t end = all.find(';', start);
        if (end == std::string::npos)
            end = all.size();
        std::string entry = all.substr(start, end - start);
        std::string value = lower(entry);
        while (!value.empty() && (value.back() == '\\' || value.back() == '/'))
            value.pop_back();
        if (value == target)
            return true;
        if (end == all.size())
            break;
        start = end + 1;
    }
    return false;
}

void ensure_path_entry(const fs::path& bin, std::vector<std::string>& changed) {
    const std::string dir = fs::absolute(bin).string();
    HKEY key = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Environment", 0, KEY_READ | KEY_WRITE, &key) !=
        ERROR_SUCCESS)
        throw std::runtime_error("cannot open the user environment registry key");

    DWORD type = 0;
    DWORD size = 0;
    LONG status = RegQueryValueExA(key, "Path", nullptr, &type, nullptr, &size);
    std::string existing;
    if (status == ERROR_SUCCESS && size > 0) {
        existing.resize(size);
        status = RegQueryValueExA(key, "Path", nullptr, &type,
                                  reinterpret_cast<LPBYTE>(existing.data()), &size);
        if (status != ERROR_SUCCESS) {
            RegCloseKey(key);
            throw std::runtime_error("cannot read the user PATH from the registry");
        }
        while (!existing.empty() && existing.back() == '\0')
            existing.pop_back();
    }

    if (!windows_path_has(existing, dir)) {
        std::string updated = existing;
        if (!updated.empty() && updated.back() != ';')
            updated += ';';
        updated += dir;
        if (RegSetValueExA(key, "Path", 0, REG_EXPAND_SZ,
                           reinterpret_cast<const BYTE*>(updated.c_str()),
                           static_cast<DWORD>(updated.size() + 1)) != ERROR_SUCCESS) {
            RegCloseKey(key);
            throw std::runtime_error("cannot update the user PATH in the registry");
        }
        SetEnvironmentVariableA("Path", updated.c_str());
        SendMessageTimeoutA(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            reinterpret_cast<LPARAM>("Environment"), SMTO_ABORTIFHUNG, 5000,
                            nullptr);
        changed.push_back("user PATH (HKCU\\Environment)");
    }
    RegCloseKey(key);
}

#else

std::string single_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";
        else
            out.push_back(c);
    }
    out += "'";
    return out;
}

enum class ShellKind { Posix, Fish, Csh };

std::string export_line(const fs::path& bin, ShellKind kind) {
    std::string dir = single_quote(bin.string());
    if (kind == ShellKind::Fish)
        return "set -gx PATH " + dir + " $PATH";
    if (kind == ShellKind::Csh)
        return "set path = ( " + dir + " $path )";
    return "export PATH=" + dir + ":\"$PATH\"";
}

void add_to_profile(const fs::path& file, const fs::path& bin, ShellKind kind,
                    std::vector<std::string>& changed) {
    std::string text;
    std::error_code ec;
    if (fs::is_regular_file(file, ec)) {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    std::string line = export_line(bin, kind);
    if (text.find(line) != std::string::npos)
        return;
    if (!file.parent_path().empty())
        fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::app);
    if (!out)
        throw std::runtime_error("cannot update shell profile '" + file.string() + "'");
    if (!text.empty() && text.back() != '\n')
        out << '\n';
    out << "# haze: add installed binaries to PATH\n";
    out << line << '\n';
    changed.push_back(file.string());
}

void ensure_path_entry(const fs::path& bin, std::vector<std::string>& changed) {
    std::string home = home_directory();
    if (home.empty())
        throw std::runtime_error("cannot determine the home directory; set HAZE_HOME");
    fs::path root(home);

    std::string shell;
    if (const char* value = std::getenv("SHELL"); value && *value)
        shell = lower(fs::path(value).filename().string());

    if (shell == "fish") {
        add_to_profile(root / ".config" / "fish" / "config.fish", bin, ShellKind::Fish, changed);
        return;
    }
    if (shell == "zsh") {
        add_to_profile(root / ".zshrc", bin, ShellKind::Posix, changed);
        return;
    }
    if (shell == "bash") {
        add_to_profile(root / ".bashrc", bin, ShellKind::Posix, changed);
        std::error_code ec;
        if (fs::is_regular_file(root / ".bash_profile", ec))
            add_to_profile(root / ".bash_profile", bin, ShellKind::Posix, changed);
        else if (fs::is_regular_file(root / ".bash_login", ec))
            add_to_profile(root / ".bash_login", bin, ShellKind::Posix, changed);
        else
            add_to_profile(root / ".profile", bin, ShellKind::Posix, changed);
        return;
    }
    if (shell == "csh" || shell == "tcsh") {
        add_to_profile(root / ".cshrc", bin, ShellKind::Csh, changed);
        return;
    }
    add_to_profile(root / ".profile", bin, ShellKind::Posix, changed);
}

#endif

bool looks_like_url(const std::string& source) {
    std::string value = lower(source);
    if (value.find("://") != std::string::npos)
        return true;
    if (value.rfind("git@", 0) == 0 || value.rfind("ssh:", 0) == 0)
        return true;
    return value.size() > 4 && value.rfind(".git") == value.size() - 4;
}

int install_project(const fs::path& root, const fs::path& bin, const std::string& haze_path,
                    const std::vector<std::string>& build_args, bool verbose) {
    Manifest manifest;
    if (!load_manifest(root.string(), manifest))
        return 1;

    bool have_entry = !manifest.entry.empty();
    if (!have_entry) {
        std::error_code ec;
        have_entry = fs::is_regular_file(root / "src" / "main.hz", ec) ||
                     fs::is_regular_file(root / "main.hz", ec);
    }
    if (!have_entry) {
        throw std::runtime_error("no entry point configured in " + (root / "haze.toml").string() +
                                 "; add entry = \"src/main.hz\" under [package]");
    }

    std::string name = manifest.name.empty() ? root.filename().string() : manifest.name;
    name = sanitize_binary_name(name);
    fs::path output = bin / name;
#if defined(_WIN32)
    if (lower(output.extension().string()) != ".exe")
        output += ".exe";
#endif
#if defined(_WIN32)
    fs::path temp = bin / ("." + name + ".haze-install.exe");
#else
    fs::path temp = bin / ("." + name + ".haze-install");
#endif

    std::error_code ec;
    fs::remove(temp, ec);
    std::vector<std::string> cmd = {haze_path, "build", "-o", temp.string()};
    cmd.insert(cmd.end(), build_args.begin(), build_args.end());

    std::printf("haze: building %s from %s\n", name.c_str(), root.string().c_str());
    std::fflush(stdout);
    int rc = run_tool(cmd, root, verbose);
    if (rc != 0) {
        fs::remove(temp, ec);
        return rc;
    }
    if (!fs::is_regular_file(temp, ec)) {
        throw std::runtime_error("build finished but no binary was written to " + temp.string());
    }

    fs::rename(temp, output, ec);
#if defined(_WIN32)
    if (ec) {
        fs::remove(output, ec);
        ec.clear();
        fs::rename(temp, output, ec);
    }
#endif
    if (ec) {
        fs::remove(temp, ec);
        throw std::runtime_error("cannot move the built binary to " + output.string());
    }
    std::printf("haze: installed %s to %s\n", name.c_str(), output.string().c_str());
    return 0;
}

int install_remote(const std::string& source, const std::string& vcs_name, const fs::path& bin,
                   const std::string& haze_path, const std::vector<std::string>& build_args,
                   bool verbose) {
    std::string vcs = vcs_name.empty() ? infer_vcs_name(source) : lower(vcs_name);
    if (vcs != "git" && vcs != "vn" && vcs != "svn")
        throw std::runtime_error("unknown vcs '" + vcs + "' (expected git, vn, or svn)");

    std::string name = repository_name(source);
    fs::path dest = source_directory() / name;
    std::error_code ec;
    if (fs::exists(dest, ec)) {
        fs::remove_all(dest, ec);
        if (ec)
            throw std::runtime_error("cannot remove old checkout '" + dest.string() + "'");
    }
    fs::create_directories(dest.parent_path(), ec);
    if (ec)
        throw std::runtime_error("cannot create source directory '" + dest.parent_path().string() +
                                 "'");

    const char* tool = vcs == "git" ? "git" : (vcs == "vn" ? "vn" : "svn");
    if (!command_exists(tool))
        throw std::runtime_error(std::string(tool) + " is required to install '" + name + "'");

    std::printf("haze: %s %s (%s) into %s\n", vcs == "svn" ? "checking out" : "cloning",
                source.c_str(), vcs.c_str(), dest.string().c_str());
    std::fflush(stdout);

    std::vector<std::string> cmd;
    if (vcs == "git")
        cmd = {"git", "clone", "--recursive", source, dest.string()};
    else if (vcs == "vn")
        cmd = {"vn", "clone", source, dest.string()};
    else
        cmd = {"svn", "checkout", source, dest.string()};

    int rc = run_tool(cmd, {}, verbose);
    if (rc != 0)
        throw std::runtime_error("failed to fetch '" + source + "'");

    if (!fs::is_regular_file(dest / "haze.toml", ec))
        throw std::runtime_error("'" + source + "' is not a haze project (no haze.toml found)");

    Manifest manifest;
    if (!load_manifest(dest.string(), manifest))
        return 1;
    if (!manifest.dependencies.empty() || fs::is_regular_file(dest / "haze.lock", ec)) {
        std::printf("haze: restoring dependencies for %s\n", name.c_str());
        std::fflush(stdout);
        int restore_rc = run_tool({haze_path, "restore"}, dest, verbose);
        if (restore_rc != 0)
            throw std::runtime_error("failed to restore dependencies for '" + name + "'");
    }

    return install_project(dest, bin, haze_path, build_args, verbose);
}

} // namespace

int project_install(const std::string& source, const std::string& vcs,
                    const std::string& haze_path, const std::vector<std::string>& build_args,
                    bool verbose) {
    if (source.empty())
        throw std::runtime_error("install expects a repository URL or project directory");

    fs::path bin = binary_directory();
    std::error_code ec;
    fs::create_directories(bin, ec);
    if (ec)
        throw std::runtime_error("cannot create install directory '" + bin.string() + "'");

    int rc = 0;
    fs::path local(source);
    if (fs::is_directory(local, ec)) {
        local = fs::weakly_canonical(local, ec);
        if (fs::is_regular_file(local / "haze.toml", ec)) {
            rc = install_project(local, bin, haze_path, build_args, verbose);
        } else if (looks_like_url(source)) {
            rc = install_remote(source, vcs, bin, haze_path, build_args, verbose);
        } else {
            throw std::runtime_error("no haze.toml found in " + local.string());
        }
    } else if (looks_like_url(source)) {
        rc = install_remote(source, vcs, bin, haze_path, build_args, verbose);
    } else {
        throw std::runtime_error("'" + source +
                                 "' is not a repository URL or an existing directory");
    }

    if (rc != 0) {
        std::fprintf(stderr, "haze: install failed (exit code %d)\n", rc);
        return rc;
    }

    std::vector<std::string> changed;
    ensure_path_entry(bin, changed);
    for (auto& file : changed)
        std::printf("haze: added %s to PATH in %s\n", bin.string().c_str(), file.c_str());
    if (!changed.empty())
        std::printf("haze: restart your shell to use the new command\n");
    return 0;
}

} // namespace haze
