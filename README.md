# Haze

[Haze](https://hazelang.org) is a DbC language with a highly optimized Immix collector, it aims to combine the functional programming and imperative programming paradigms, while making compile-time checks of a program's contracts a core language feature.

Build the self hosted compiler with:

```sh
haze haze2/main.hz -L:build -l:qbe
```

## Resources

- [Documentation](https://www.haze-lang.cc/guide/site/index.html)
- [Site](https://www.haze-lang.cc)
- [Source](https://veinsforge.top/navid/haze)
- [Discord](https://discord.gg/nCGTGczgF3)

## Examples

A simple program iterating over a list:

```haze
fn main() {
    for x in ["hello", "world"] {
        print(x)
    }
}
```

Contracts:

```haze
type Positive = i32 : invariant self > 0

fn half(n Positive) i32 => n / 2

fn main() {
    print(half(10))
    print(half(-4))
}
```

The first call is checked at compile time, and the second is rejected (again at compile time) with an error that points at both the failing call and the contract it broke:

```
error: invariant not satisfied
  --> main.hz:5:16
   |
 1 | type Positive = i32 : invariant self > 0
   |                       ------------------ required by this invariant
...
 5 |     print(half(-4))
   |                ^^ `self` is -4, but `self > 0` must hold
```

Values the compiler cannot verify, such as ones read at runtime, are built with checked construction (`Positive { n }?`), which returns the failure to the caller instead of aborting.

---

(C) Navid Momtahen - 2026

License: GPL-3.0-only
