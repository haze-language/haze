# Haze Benchmarks

Benchmarked **2026-12-08 00:13:38 GMT** through **2026-12-08 00:17:22 GMT**.

## Machine

| Statistic | Value |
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
haze v0.0.4 44efbe12b020 (uqbe target amd64_sysv)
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
| allocs | 7.003 | 15.315 | 35.475 | 2.539 | Goose |
| arith | 10.711 | 12.800 | 13.290 | 11.081 | Haze |
| calls | 2.859 | 3.400 | 1.776 | 3.025 | D |
| fact | 0.339 | 0.967 | 1.788 | 0.576 | Haze |
| fib | 0.345 | 39.065 | 24.777 | 0.754 | Haze |
| fib_iter | 2.794 | 3.467 | 4.137 | 3.069 | Haze |
| maps | 361.630 | 913.562 | 1029.669 | 443.964 | Haze |
| matrix | 1.959 | 3.629 | 2.511 | 1.483 | Goose |
| primes | 4.554 | 6.042 | 5.940 | 5.276 | Haze |
| sieve | 2.145 | 3.013 | 3.068 | 2.044 | Goose |
| sort | 6.461 | 7.103 | 10.703 | 39.375 | Haze |
| strings | 1.011 | 1489.949 | 2.232 | 0.862 | Goose |

### Relative to Haze

A value below 1.00× means that language was faster than Haze on that benchmark.

| Benchmark | Go / Haze | D / Haze | Goose / Haze |
| --- | ---: | ---: | ---: |
| allocs | 2.19× | 5.07× | 0.36× |
| arith | 1.20× | 1.24× | 1.03× |
| calls | 1.19× | 0.62× | 1.06× |
| fact | 2.85× | 5.27× | 1.70× |
| fib | 113.23× | 71.82× | 2.19× |
| fib_iter | 1.24× | 1.48× | 1.10× |
| maps | 2.53× | 2.85× | 1.23× |
| matrix | 1.85× | 1.28× | 0.76× |
| primes | 1.33× | 1.30× | 1.16× |
| sieve | 1.40× | 1.43× | 0.95× |
| sort | 1.10× | 1.66× | 6.09× |
| strings | 1473.74× | 2.21× | 0.85× |

### Wins

| Language | Fastest in |
| --- | ---: |
| Haze | 7 |
| Go | 0 |
| D | 1 |
| Goose | 4 |

Raw hyperfine data for each benchmark is written next to its sources as `benchmarks/<name>.json`.
