add_rules("mode.debug", "mode.release")
set_languages("c99", "c++23")

-- The Haze runtime: static archive linked into every produced executable.
target("hazert")
    set_kind("static")
    set_default(true)
    add_files("runtime/*.cpp")
    add_includedirs("runtime")
    if is_plat("windows") and is_toolchain("msvc") then
        add_cxxflags("/EHs-c-", "/GR-")
    else
        add_cxxflags("-fno-exceptions", "-fno-rtti")
    end
target("hazert_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/runtime_test.cpp")
    add_includedirs("runtime")
    add_deps("hazert")

-- The Haze compiler.  UQBE is compiled in as a library; main.c is replaced by
-- ../qbe/libqbe.c.
target("hz")
    set_kind("binary")
    set_default(true)
    add_files("src/*.cpp")
    add_files(
        "../qbe/libqbe.c",
        "../qbe/abi.c",
        "../qbe/alias.c",
        "../qbe/cfg.c",
        "../qbe/copy.c",
        "../qbe/emit.c",
        "../qbe/fold.c",
        "../qbe/gcm.c",
        "../qbe/getopt.c",
        "../qbe/gvn.c",
        "../qbe/ifopt.c",
        "../qbe/live.c",
        "../qbe/load.c",
        "../qbe/mem.c",
        "../qbe/parse.c",
        "../qbe/rega.c",
        "../qbe/simpl.c",
        "../qbe/spill.c",
        "../qbe/ssa.c",
        "../qbe/util.c",
        "../qbe/amd64/targ.c",
        "../qbe/amd64/sysv.c",
        "../qbe/amd64/isel.c",
        "../qbe/amd64/emit.c",
        "../qbe/amd64/winabi.c",
        "../qbe/arm64/targ.c",
        "../qbe/arm64/abi.c",
        "../qbe/arm64/isel.c",
        "../qbe/arm64/emit.c",
        "../qbe/rv64/targ.c",
        "../qbe/rv64/abi.c",
        "../qbe/rv64/isel.c",
        "../qbe/rv64/emit.c"
    )
    add_includedirs("src", "../qbe", "../qbe/amd64", "../qbe/arm64", "../qbe/rv64")
