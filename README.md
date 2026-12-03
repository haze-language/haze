## Haze

[Haze](https://hazelang.org) is a DbC language with a highly optimized Immix garbage collector, it aims to combine the functional programming and imperative programming paradigms, while making compile-time checks of a program's contracts a core language feature.

Contracts live next to the code they describe. Functions declare preconditions and postconditions, and types declare invariants, all written as plain pure predicates. The compiler checks what it can at compile time, and anything it cannot establish has to be handled explicitly, so a failed contract is always a value you deal with, never a crash.

Haze has sum types with exhaustive pattern matching, `Option` and `Result` for missing and failed values, and no `unwrap`: you test a value with `is` or `match` and handle both outcomes. Functions are ordinary free functions that can be called with method syntax, and every file is a module.

Example:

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

The first call is checked at compile time, and the second is rejected with an error that points at both the failing call and the contract it broke:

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

Haze is in early development, so the language and its tooling will change.

(C) Navid Momtahen - 2026

License: GPL-3.0-only
