---
title: Command-Line Tool
description: Commands, flags, targets, release behaviour, output defaults, and environment variables.
---

The compiler is a single executable named `haze`. It compiles one entry file, follows its `use` declarations, and produces an executable, assembly, object file, or UQBE IL. It also provides a formatter, an AST printer, a test runner, and a language server.

## Commands

| Command                    | Behaviour                                                                         |
| -------------------------- | --------------------------------------------------------------------------------- |
| `haze file.hz`             | Compile and link an executable                                                    |
| `haze build [file.hz]`     | Compile an executable; with no file, build the `haze.toml` entry point            |
| `haze` (no file)           | Build the entry point configured in `haze.toml`                                   |
| `haze run [file.hz]`       | Compile and run the executable                                                    |
| `haze check [file.hz]`     | Parse and type-check without generating output                                    |
| `haze compile file.hz`     | Alias for ordinary compilation                                                    |
| `haze asm file.hz`         | Stop after assembly                                                               |
| `haze qbe file.hz`         | Stop after UQBE IL                                                                |
| `haze fmt file.hz`         | Format to standard output                                                         |
| `haze fmt -w file.hz`      | Format in place                                                                   |
| `haze fmt -fcheck file.hz` | Fail if the file is not formatted                                                 |
| `haze fmt -w dir`          | Format every `.hz` file under a directory recursively, in place                    |
| `haze fmt -fcheck dir`     | Fail if any `.hz` file under a directory is not formatted                         |
| `haze fmt -stdin`          | Read source from standard input and write formatted source                        |
| `haze ast file.hz`         | Parse and print the syntax tree                                                   |
| `haze test path`           | Run test blocks in a file or directory                                            |
| `haze test -parallel path` | Run test files concurrently                                                       |
| `haze lsp`                 | Run the language server on standard input and output                              |
| `haze ref`                 | Write `HAZE_LANGUAGE_REFERENCE.adoc` to the current directory                     |
| `haze doctor`              | Print installation, toolchain, VCS, CPU, memory, runtime, and project diagnostics |

## Flags

| Flag                   | Meaning                                       |
| ---------------------- | --------------------------------------------- |
| `-o file` or `-o:file` | Output path                                   |
| `-target:name`         | Select a UQBE target                          |
| `-S`                   | Stop after assembly                           |
| `-c`                   | Stop after object file                        |
| `-qbe`                 | Stop after UQBE IL emission                   |
| `-parallel`            | Run test files concurrently (test only)       |
| `-release`             | Omit runtime contract and invariant checks    |
| `-immix:real`          | Use the Immix mark-region collector (default) |
| `-immix:ms`            | Use the parallel mark-and-sweep collector     |
| `-D:NAME=value`        | Define a compile-time value for `env.get_def` |
| `-d`                   | Link dynamically; the default is static       |
| `-keep`                | Keep temporary files                          |
| `-cc:path`             | C compiler used for assembly and linking      |
| `-runtime:path`        | Path to the runtime archive                   |
| `-L:dir`               | Add a linker search directory                 |
| `-l:lib`               | Link an external library                      |
| `-v`                   | Print the version                             |
| `-verbose`             | Print the tool commands                       |
| `-w`                   | Format in place                               |
| `-fcheck`              | Fail if formatting differs                    |
| `-stdin`               | Read formatting input from standard input     |
| `-h`                   | Print help                                    |

GNU-style long flags such as `--help` are rejected. Use single-dash forms.

## Project Manifest

A directory containing `haze.toml` is a project root. When no source file is given, `haze`, `haze run`, `haze build`, `haze check`, and the emit commands use the entry point from the manifest. If an explicit file is given, the manifest's build settings for that project still apply.

The manifest is validated on every build. Syntax errors, unknown keys, duplicate keys, and wrong value types are reported with the same caret diagnostics as source errors.

```toml
[package]
name = "hello"
version = "0.1.0"
haze = "0.0.3"
license = "GPL-3.0-only"
entry = "src/main.hz"

[build]
target = "amd64_sysv"
release = true
dynamic = false
cc = "clang"
runtime = "vendor/libhazert.a"
automation = "build.hz"
libs = ["m"]
lib-dirs = ["vendor/lib"]
cc-flags = ["-Wl,--as-needed"]

[dependencies]
example = { vcs = "git", url = "https://example.com/example.git", rev = "v1.2.0" }
```

`[package]` accepts `name` (required when the table is present), `version`, `haze`, `license`, and `entry`. `entry` must be a `.hz` file relative to the project root. If it is omitted, `src/main.hz` and then `main.hz` are tried. A build with no file and no matching entry point fails with a hint.

`[build]` keys mirror the compiler flags:

| Key          | Equivalent flag                                                          |
| ------------ | ------------------------------------------------------------------------ |
| `target`     | `-target:name`                                                           |
| `release`    | `-release`                                                               |
| `dynamic`    | `-d`                                                                     |
| `cc`         | `-cc:path`                                                               |
| `runtime`    | `-runtime:path`                                                          |
| `automation` | Runs a Haze build script before compiling (relative to the project root) |
| `libs`       | `-l:lib` (array)                                                         |
| `lib-dirs`   | `-L:dir` (array)                                                         |
| `cc-flags`   | Extra flags for the C compiler and linker                                |

Command-line flags take precedence over manifest values. `libs`, `lib-dirs`, and `cc-flags` are combined with flags given on the command line. Relative `runtime` and `lib-dirs` paths are resolved against the project root.

`[dependencies]` maps a package name to either a URL string or an inline table with `vcs` (`git`, `vn`, or `svn`), `url`, and `rev`.

## Build Scripts and Defines

Values can be embedded into the compiled program and read back with `env.get_def`, which returns `Option[str]`:

```haze
use std/env {get_def}

fn main() {
    match get_def("GIT_HASH") {
        Some(hash) => print(hash)
        None       => print("unknown")
    }
}
```

Define values from the command line with a repeatable `-D:NAME=value` flag:

```sh
haze build -D:GIT_HASH="$(git rev-parse HEAD)"
```

For values that should be computed on every build, point `[build]` at a Haze build script with `automation = "build.hz"`. The script runs from the project root before the program is compiled and defines values with `std/build::define`:

```haze
use std/build {define}
use std/process {output}

fn main() {
    const rev = match output("git rev-parse HEAD") {
        Success(text) => text
        Error(_)      => "unknown"
    }
    match define("GIT_HASH", rev) {
        Success(ok) => {
        }
        Error(_) => {
        }
    }
}
```

Command-line `-D` values take precedence over values defined by the script. The script runs for commands that produce a program (`build`, `run`, `compile`, `asm`, and `uqbe`); `check`, `fmt`, and `test` do not run it. Defines are generic name/value pairs, so a build script can compute anything (VCS revisions, timestamps, feature flags) with `std/process` and the rest of the standard library.

## Targets

| Target        | Architecture | Platform         |
| ------------- | ------------ | ---------------- |
| `amd64_sysv`  | x86-64       | System V ABI     |
| `amd64_apple` | x86-64       | macOS            |
| `amd64_win`   | x86-64       | Windows          |
| `arm64`       | AArch64      | Default platform |
| `arm64_apple` | AArch64      | macOS            |
| `arm64_win`   | AArch64      | Windows          |
| `rv64`        | RISC-V 64    | Default platform |

Platform aliases such as `linux/amd64`, `darwin/arm64`, and `windows/amd64` are accepted. The default target is the host target supplied by UQBE. A cross-target build needs a C compiler capable of assembling and linking for the target.

## Output Defaults

| Mode               | Default output                                         |
| ------------------ | ------------------------------------------------------ |
| Executable         | Input path with the extension removed                  |
| `-qbe`             | `<input>.ssa`                                          |
| `-S`               | `<input>.s`                                            |
| `-c`               | `<input>.o`                                            |
| Windows executable | The same path with `.exe` when no extension is present |

`-o -` or `-o:-` writes IL or assembly to standard output. Executable mode requires a real output path.

## Release Mode

`-release` removes `runtime` contract checks. It does not disable compile-time verification or remove test assertions.

| Check                                   | Debug | Release |
| --------------------------------------- | ----- | ------- |
| Compile-time contract verification      | Yes   | Yes     |
| Compile-time construction checks        | Yes   | Yes     |
| `runtime` preconditions                 | Yes   | No      |
| `runtime` postconditions                | Yes   | No      |
| `runtime` loop invariants               | Yes   | No      |
| Checked-construction invariant checks   | Yes   | No      |
| Index bounds checks                     | Yes   | Yes     |
| `assert` in tests                       | Yes   | Yes     |

## Formatting

`haze fmt` uses four spaces per indentation level, a target line width of 100 columns, and a token-based layout that normalizes operator spacing, contract colons, braces, and alignment. It preserves blank-line groups and collapses some single-return blocks into `=>` bodies. It also rewrites an exhaustive two-arm `match` with an empty `Success`/`Error` or `Some`/`None` arm into an equivalent `if ... is ...` expression. `-w` writes the result back; `-fcheck` exits non-zero when the file is not formatted. When given a directory, `haze fmt` processes every `.hz` file beneath it recursively.

The formatter does not type-check and does not evaluate `@cfg`. A malformed token stream fails to format.

## Environment Variables

| Variable               | Effect                                                        |
| ---------------------- | ------------------------------------------------------------- |
| `HAZE_RUNTIME`         | Path to the runtime archive when `-runtime:path` is not given |
| `HAZE_CC`              | C compiler when `-cc:path` is not given                       |
| `CC`                   | Fallback C compiler                                           |
| `HAZE_HEAP_SIZE`       | Runtime heap size for the generated program                   |
| `HAZE_GC_MODE`         | Override the collector: `real` or `ms`                        |
| `HAZE_GC_WORKERS`      | Number of collector workers                                   |
| `HAZE_GC_NURSERY`      | Nursery size in bytes before a minor collection               |
| `HAZE_GC_GENERATIONAL` | Set to `0` to disable nursery/minor collections               |
| `HAZE_GC_HEAP_BUDGET`  | Minimum full-collection byte budget                           |
| `HAZE_GC_EVAC`         | Enable experimental opportunistic evacuation (`1`)            |
| `HAZE_GC_LOG`          | Enable collector logging                                      |
| `HAZE_GC_VERIFY`       | Enable collector verification                                 |
| `HAZE_GC_POISON`       | Poison reclaimed memory                                       |
| `HAZE_GC_STRESS`       | Enable collector stress behaviour                             |

The runtime variables affect the generated program, not the compiler.

## Diagnostics

Errors use a Rust-style source snippet with a primary label, optional secondary labels, notes, and hints. A warning is printed with a file, line, and column. Color is enabled only when the output stream is a terminal.

The exit status is zero on success and non-zero on a compile, link, or runtime failure. A `main` returning `i32` supplies the process exit status; a `void` main exits with zero.

## Language Server

`haze lsp` runs a JSON-RPC server on standard input and output. It supports full-document synchronization, completion (triggered by `:` and `.`), signature help (triggered by `(` and `,`), hover, and go-to-definition. Diagnostics publication, formatting, rename, and code actions are not implemented.

For formatting in an editor, run `haze fmt -w` on save. For a syntax check, run `haze check file.hz`.
