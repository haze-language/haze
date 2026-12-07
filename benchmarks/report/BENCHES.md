# Haze Benchmarks

Benchmarked **2026-12-07 22:44:28 GMT** through **2026-12-07 22:48:09 GMT**.

## Machine

| | |
| --- | --- |
| Host | Resonance |
| OS | Linux 6.14.0-37-generic |
| Kernel | Linux 6.14.0-37-generic x86_64 |
| Architecture | x86_64 |
| CPU | AMD Ryzen 5 5600 6-Core Processor (up to 4470.0000 MHz) |
| Cores | 6 physical / 12 logical (1 socket × 6 cores × 2 threads) |
| Memory | 31.26 GiB |

## Compilers

### Haze

```text
haze v0.0.3 2f75736c170e (uqbe target amd64_sysv)
```

### Go

```text
go version go1.25.2 linux/amd64
```

### D (LDC)

<details>
<summary><code>ldc2 --version</code></summary>

```text
LDC - the LLVM D compiler (1.36.0):
  based on DMD v2.106.1 and LLVM 17.0.6
  built with LDC - the LLVM D compiler (1.36.0)
  Default target: x86_64-pc-linux-gnu
  Host CPU: znver3
  http://dlang.org - http://wiki.dlang.org/LDC


  Registered Targets:
    aarch64     - AArch64 (little endian)
    aarch64_32  - AArch64 (little endian ILP32)
    aarch64_be  - AArch64 (big endian)
    amdgcn      - AMD GCN GPUs
    arm         - ARM
    arm64       - ARM64 (little endian)
    arm64_32    - ARM64 (little endian ILP32)
    armeb       - ARM (big endian)
    avr         - Atmel AVR Microcontroller
    bpf         - BPF (host endian)
    bpfeb       - BPF (big endian)
    bpfel       - BPF (little endian)
    hexagon     - Hexagon
    lanai       - Lanai
    loongarch32 - 32-bit LoongArch
    loongarch64 - 64-bit LoongArch
    m68k        - Motorola 68000 family
    mips        - MIPS (32-bit big endian)
    mips64      - MIPS (64-bit big endian)
    mips64el    - MIPS (64-bit little endian)
    mipsel      - MIPS (32-bit little endian)
    msp430      - MSP430 [experimental]
    nvptx       - NVIDIA PTX 32-bit
    nvptx64     - NVIDIA PTX 64-bit
    ppc32       - PowerPC 32
    ppc32le     - PowerPC 32 LE
    ppc64       - PowerPC 64
    ppc64le     - PowerPC 64 LE
    r600        - AMD GPUs HD2XXX-HD6XXX
    riscv32     - 32-bit RISC-V
    riscv64     - 64-bit RISC-V
    sparc       - Sparc
    sparcel     - Sparc LE
    sparcv9     - Sparc V9
    systemz     - SystemZ
    thumb       - Thumb
    thumbeb     - Thumb (big endian)
    ve          - VE
    wasm32      - WebAssembly 32-bit
    wasm64      - WebAssembly 64-bit
    x86         - 32-bit X86: Pentium-Pro and above
    x86-64      - 64-bit X86: EM64T and AMD64
    xcore       - XCore
    xtensa      - Xtensa 32
```

</details>

### Goose

```text
goose runtime 4d3da949e563

C compiler:   gcc 13.3.0, found on PATH
              /usr/bin/cc
C++ compiler: /usr/bin/g++
style:        cc
id:           gcc-13.3.0-a920ca84
cmake:       /usr/bin/cmake (3.28.3)
git:         /usr/bin/git (2.43.0)
built in:     physics, gfx, audio, ui
GOOSE_HOME:   /home/navid/.goose
```

## Method

Every program is built in release mode and timed with [hyperfine](https://github.com/sharkdp/hyperfine) using 10 warmup runs; the table reports the mean wall-clock time. Lower is better.

| Language | Build command |
| --- | --- |
| Haze | `haze <name>.hz -release` |
| Go | `go build <name>_go.go` |
| D | `ldc2 -O2 -release -boundscheck=off <name>_d.d` |
| Goose | `goose build <name>_goose.goose -O2 --offline` |

## Results

| Benchmark | Haze (ms) | Go (ms) | D (ms) | Goose (ms) | Fastest |
| --- | ---: | ---: | ---: | ---: | :--- |
| allocs | 8.692 | 15.462 | 36.299 | 2.531 | Goose |
| arith | 10.841 | 12.804 | 13.464 | 11.189 | Haze |
| calls | 2.864 | 3.518 | 1.919 | 3.101 | D |
| fact | 0.341 | 0.987 | 1.785 | 0.585 | Haze |
| fib | 0.349 | 39.657 | 24.870 | 0.760 | Haze |
| fib_iter | 2.800 | 3.436 | 4.109 | 3.031 | Haze |
| maps | 532.604 | 796.364 | 798.245 | 305.848 | Goose |
| matrix | 1.872 | 3.433 | 2.236 | 1.376 | Goose |
| primes | 4.507 | 5.910 | 5.976 | 5.223 | Haze |
| sieve | 2.200 | 2.986 | 3.098 | 2.075 | Goose |
| sort | 6.515 | 7.094 | 10.929 | 40.038 | Haze |
| strings | 1.025 | 1550.531 | 2.277 | 0.864 | Goose |

### Relative to Haze

A value below 1.00× means that language was faster than Haze on that benchmark.

| Benchmark | Go / Haze | D / Haze | Goose / Haze |
| --- | ---: | ---: | ---: |
| allocs | 1.78× | 4.18× | 0.29× |
| arith | 1.18× | 1.24× | 1.03× |
| calls | 1.23× | 0.67× | 1.08× |
| fact | 2.89× | 5.23× | 1.72× |
| fib | 113.63× | 71.26× | 2.18× |
| fib_iter | 1.23× | 1.47× | 1.08× |
| maps | 1.50× | 1.50× | 0.57× |
| matrix | 1.83× | 1.19× | 0.74× |
| primes | 1.31× | 1.33× | 1.16× |
| sieve | 1.36× | 1.41× | 0.94× |
| sort | 1.09× | 1.68× | 6.15× |
| strings | 1512.71× | 2.22× | 0.84× |

### Wins

| Language | Fastest in |
| --- | ---: |
| Haze | 6 |
| Go | 0 |
| D | 1 |
| Goose | 5 |

Raw hyperfine data for each benchmark is written next to its sources as `benchmarks/<name>.json`.
