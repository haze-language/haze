---
title: Compile Time and Runtime
description: How contracts are verified at compile time, and how to opt into runtime checks.
---

Contracts are verified at **compile time** by default. The verifier proves a clause or rejects it when the facts show it is false. A clause it cannot prove is left alone (reported by `-critic`, and a compile error with `-strict`). A clause is only checked when the program runs if it is explicitly prefixed with the `runtime` keyword.

```haze
fn below(n i32) i32
    : pre n < 10
=> n

fn main() {
    print(below(3))      // proven
    print(below(12))     // compile-time error
}
```

Add `runtime` to keep a check that depends on values the verifier cannot reason about, or that you want to enforce on real inputs:

```haze
fn below(n i32) i32
    : runtime pre n < 10
=> n
```

The keyword is accepted on `pre`, `post`, and loop `invariant` clauses. A `runtime` clause is never evaluated at compile time, so even a constant violation is deferred to the running program:

```haze
fn main() {
    const lower = 1
    for i in 0..4
        : runtime invariant lower > 3
    {
        print(i)
    }
}
```

## Pipeline

The compiler parses, resolves modules, checks types, and verifies the checked program. Verification folds module constants to a fixed point and then proves each contract using interval arithmetic, path conditions, and small function summaries:

- A clause that is provably true is discharged and disappears from codegen.
- A clause that is provably false is a compile error at the clause and, for call-site obligations, at the call.
- A clause that cannot be proven is accepted. Passing `-critic` prints these obligations as warnings, so an incomplete proof is visible without blocking a build. Passing `-strict` promotes them to compile errors, so a build succeeds only when every obligation was discharged. Such a clause is never checked at run time unless it is marked `runtime`.

`runtime` clauses are left untouched by the verifier and are emitted as checks by codegen.

## What the Verifier Decides

The verifier tracks, for every expression, an integer interval, a linear form, and a container length (as a constant or a relation such as `xs.len - i`). It narrows those facts along `if`/`else` conditions and loop invariants and uses them to prove obligations.

| Construct                                              | Verified at compile time                                  |
| ------------------------------------------------------ | --------------------------------------------------------- |
| Integer, float, boolean, string literals               | Yes                                                        |
| Unary `-`, `~`, `!`                                    | Yes                                                        |
| Binary arithmetic, comparison, bitwise, shifts         | Yes                                                        |
| `&&`, `\|\|`                                            | Yes                                                        |
| `if`, block expression                                 | Yes                                                        |
| `cast`, `trunc`                                        | Yes                                                        |
| Calls to non-generic functions                         | Yes, using preconditions and result summaries              |
| Field access `.len`, indexing                          | Yes, from container-length facts and bounds reasoning      |
| Record literal                                         | Yes, for construction checks; field facts are not yet propagated to postconditions |
| `match`, `is`, interpolation, lambda                   | Limited                                                    |

For a call, the verifier checks the callee's preconditions against the arguments, then records the callee's postconditions as facts about the result. This is how a chain such as `decode_u64(encode_u64(0), 0)` is proven: `encode_u64(0).len` is known to be at least `1` from its `post r => r.len > 0`, and `0` is compared against that length.

## Forwarded Preconditions

A function that hands one of its own parameters to a callee inherits the callee's requirement. When the verifier cannot discharge that requirement at the forwarding call, but the requirement constrains only the enclosing function's parameters, it becomes an inferred precondition of the enclosing function instead of a compile error:

```haze
fn need_host(host str) Result[str, i32]
    : pre host.len > 0
=> Success(host)

// The call below cannot be proven from `host` alone. The verifier records
// `host.len > 0` as an inferred precondition of `client`.
fn client(host str) Result[str, i32] {
    const value = need_host(host)?
    return Success(value)
}

fn main() {
    // The inferred precondition is checked here, against the real argument.
    const value = client("example.com")
    if value is Success(text)
        print(text)
}
```

Inference only carries a requirement outwards; it does not make an obligation disappear. Every call to the wrapper is checked against the inferred clause exactly like an explicit `pre`, and a call that provably violates it is a compile error. A private function that is never called keeps the original diagnostic instead of silently inheriting a requirement. Add an explicit `: pre` clause when the requirement is part of the documented interface.

## Decision Matrix

| Contract                            | Compile-time result                      | What happens                     |
| ----------------------------------- | ---------------------------------------- | -------------------------------- |
| Precondition at a call site         | Proven                                   | Accepted                         |
| Precondition at a call site         | Proven false                             | Compile error at the call site   |
| Precondition at a call site         | Not proven                               | Accepted; `-critic` warns; `-strict` errors |
| Precondition marked `runtime`       | —                                        | Runtime check before the body    |
| Postcondition                       | Proven                                   | Accepted                         |
| Postcondition                       | Proven false                             | Compile error                    |
| Postcondition                       | Not proven                               | Accepted; `-critic` warns; `-strict` errors |
| Postcondition marked `runtime`      | —                                        | Runtime check at each return     |
| Loop invariant                      | Proven                                   | Accepted                         |
| Loop invariant                      | Proven false                             | Compile error                    |
| Loop invariant                      | Not proven                               | Accepted; `-critic` warns; `-strict` errors |
| Loop invariant marked `runtime`     | —                                        | Runtime check each iteration     |
| Normal construction                 | Constants and invariant proven           | Accepted                         |
| Normal construction                 | Constants and invariant false            | Compile error                    |
| Checked construction `T { .. }?`    | Invariant may fail                       | Returns `Error` at runtime       |

## Runtime Failures

A failed `runtime` precondition, postcondition, or loop invariant aborts the program; it does not return an error value. Expected failure belongs in `Result`, or in checked construction.

## Release Mode

`-release` removes every `runtime` check. Compile-time verification is unchanged, so a clause that is proven false is still rejected and a clause that is not proven is still left alone (reported by `-critic`, and a compile error with `-strict`).

| Check                                   | Debug build | `-release` |
| --------------------------------------- | ----------- | ---------- |
| Compile-time contract verification      | Yes         | Yes        |
| Compile-time construction checks         | Yes         | Yes        |
| `runtime` preconditions                 | Yes         | No         |
| `runtime` postconditions                | Yes         | No         |
| `runtime` loop invariants               | Yes         | No         |
| Checked-construction invariant checks   | Yes         | No         |
| Index bounds checks                     | Yes         | Yes        |
| `assert` in tests                       | Yes         | Yes        |

## Strict Mode

`-strict` runs the same verifier but treats every clause it cannot discharge as a compile error. It does not add reasoning power; it makes the proof boundary explicit. Use it in CI when "accepted but unproved" is not acceptable, and use `runtime` for clauses that genuinely depend on values outside the verifier's domain.

## Why Clauses Are Proven, Not Just Checked

The verifier is a static analyzer, not a concrete evaluator. It reasons over ranges and relations: `r >= 0 && r <= n` is proven from the facts tracked for `r` and `n`, not by running the function. The verifier never turns an unproven clause into a runtime check; use `runtime` to check a specific clause while the program runs, and `-release` to drop those checks in production builds.

## Placement

Place a precondition where the obligation belongs to the caller and a postcondition where the guarantee belongs to the callee. A precondition that is really a type invariant belongs in a refinement type. A postcondition that is really a property of a value belongs in a record invariant. A contract that restates the return type adds noise.

## Debugging

A compile-time failure points at the clause and, when relevant, the call site. The message names the failing comparison and the facts known at that point. Add `-critic` to see every obligation the verifier could not discharge. The usual causes are an argument outside the documented domain, a fact the verifier cannot track (such as a value returned by an impure helper), or a postcondition over a value the verifier does not summarise.

If the caller can legitimately pass the value, the precondition is too strong. If the callee can legitimately return the value, the postcondition is too strong. If neither is true, the implementation is wrong. If the property genuinely depends on runtime input, mark the clause `runtime`.
