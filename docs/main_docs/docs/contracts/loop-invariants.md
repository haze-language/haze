---
title: Loop Invariants
description: Loop header invariants, boundaries, compile-time proofs, and runtime checks.
---

A loop invariant is a boolean predicate that must hold every time the loop reaches its header. Invariants are checked before the loop condition on each iteration, including before the first.

## Syntax

An invariant follows the loop header and precedes the body. Multiple invariants use repeated `: invariant` clauses.

```haze
for i in 0..values.len
    : invariant i >= 0
    : invariant i <= values.len
{
    process(values[i])
}
```

The same form applies to for-in and condition loops.

```haze
for value in values
    : invariant seen.len <= values.len
{
    seen += [value]
}

for index < limit
    : invariant index >= 0
{
    index += 1
}
```

The expression must be `bool`.

## Boundaries

A range loop checks its invariant at the header before the exit test, including the terminal index. Use an inclusive boundary for a property that holds while the body executes.

```haze
for i in 0..n
    : invariant i <= n      // holds at i == n
{
    // body
}

for i in 0..n
    : invariant i < n       // fails at i == n
{
    // body
}
```

A `break` can leave the loop before a later header check.

A for-in loop captures the list length at entry. The length is not re-read, so appending during iteration does not change the number of visits.

## Compile-Time Proofs and Runtime Checks

Loop invariants are proven at compile time by default. The verifier establishes the invariant at the loop header; a constant-false invariant is a compile error, and an invariant it cannot prove is reported by `-critic` but accepted.

```haze
const floor = 1
for i in 0..4
    : invariant floor > 3      // compile-time error
{
    print(i)
}
```

To check an invariant while the program runs instead, prefix it with `runtime`. A `runtime` invariant is never evaluated at compile time, so a constant violation is deferred to the loop:

```haze
fn main() {
    const lower = 1
    for i in 0..4
        : runtime invariant lower > 3     // aborts when the loop runs
    {
        print(i)
    }
}
```

A failed `runtime` invariant aborts with `loop invariant failed`. `-release` removes these runtime checks; compile-time verification is unchanged.

## Checking, Not Assuming

Loop invariants are checked, not assumed when proving a postcondition or another invariant. If a postcondition depends on a property that holds because of the loop invariant, state the property in the postcondition as well or factor the loop into a function with its own contract.

## Writing an Invariant

A useful invariant describes the relationship between the loop variable and the accumulator.

```haze
fn range(lo i32, hi i32) List[i32]
    : pre lo >= 0
    : pre lo <= hi
    : post r => r.len == hi - lo
{
    var out List[i32] = []
    for i in lo..hi
        : invariant out.len == i - lo
    {
        out += [i]
    }
    return out
}
```

The invariant holds at the start, after each append, and at the terminal header check. The postcondition is checked independently.

```haze
fn sum_to(n i32) i32 {
    var total = 0
    for i in 0..n
        : invariant total == i * (i - 1) / 2
    {
        total += i
    }
    return total
}
```

## Defer

A defer inside a loop body runs at the end of each iteration. The next header check sees the effects of the previous iteration's defers. Keep invariants independent of cleanup side effects when possible.

## Release Mode

`-release` removes `runtime` loop-invariant checks. Compile-time verification remains, so a clause that is proven false is still rejected and a clause that is not proven is still reported by `-critic`.

## Summary

| Loop form         | Invariant scope  | Compile-time verification                  |
| ----------------- | ---------------- | ------------------------------------------ |
| `for i in lo..hi` | `i`, outer names | Proven from the loop range and body        |
| `for x in list`   | `x`, outer names | Proven from the collection length          |
| `for condition`   | Outer names      | Proven from narrowed condition facts       |
| Bare `for`        | Outer names      | Proven from facts at the header            |

| Property                     | Rule                                                 |
| ---------------------------- | ---------------------------------------------------- |
| Checked when                 | At the loop header, before the condition             |
| Initial check                | Yes, before the first body execution                 |
| Terminal check               | Yes for range and for-in loops                       |
| Multiple clauses             | All conjunctive                                      |
| Default                      | Proven at compile time                               |
| `runtime` clause             | Aborts at run time when false                        |
| `-release`                   | `runtime` checks removed; compile-time proofs remain |
| Used to prove postconditions | No                                                   |
