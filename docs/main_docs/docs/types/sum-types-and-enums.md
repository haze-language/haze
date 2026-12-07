---
title: Sum Types and Enums
description: Variants, payloads, generic sums, recursive types, enums, and matching.
---

A sum type is exactly one of a fixed set of variants. A variant may carry fields. An enum is a sum whose variants are bare names.

## Declaring a Sum Type

Variants follow a leading pipe. Each variant may have a parenthesized list of named fields.

```haze
type Shape =
    | Circle(radius f64)
    | Rect(width f64, height f64)
    | Dot
```

A variant without fields is a bare name. Fields are written as `name Type` pairs separated by commas.

A sum type may be generic and recursive, provided recursion passes through a managed reference.

```haze
type Maybe[T] = | Nothing | Just(value T)

type Tree[T] =
    | Leaf
    | Node(left Tree[T], value T, right Tree[T])
```

Sum types are managed values. Enums are scalar values.

## Constructing a Sum Value

A variant with fields uses call syntax. A variant without fields is a bare expression. Type arguments are inferred from the fields when possible.

A variant is written with the sum type as qualifier, as in `Shape.Circle(2.0)`. When the expected type is already known, a leading dot is accepted instead, as in `.Circle(2.0)`.

```haze
const circle = Shape.Circle(2.0)
const tree = Tree.Node(Tree.Leaf, 2, Tree.Node(Tree.Leaf, 3, Tree.Leaf))
const maybe = Maybe.Just(7)
```

A leading dot is accepted only when the expected type is known, as in a typed declaration.

```haze
const circle Shape = .Circle(2.0)
const tree Tree = .Node(.Leaf, 2, .Leaf)
const nothing Maybe[i32] = .Nothing
const text Maybe[str] = .Just("hello")
```

If the expected type cannot be determined, qualify the variant explicitly.

```haze
const dot = Shape.Dot
const empty = Json.JsonNull
```

A sum type cannot declare invariants. Enforce constraints in constructor functions or wrap the sum in a record with an invariant.

## Matching

```haze
fn area(shape Shape) f64 => match shape {
    Circle(radius) => 3.14159 * radius * radius
    Rect(width, height) => width * height
    Dot => 0.0
}
```

The number of bindings must match the number of fields. `_` in a binding position ignores a field. A bare `_` arm matches any remaining variant.

```haze
fn radius_or_zero(shape Shape) f64 => match shape {
    Circle(radius) => radius
    _ => 0.0
}
```

A match without a wildcard must list every variant.

## Testing a Sum Value

```haze
if shape is Circle(radius) {
    print(radius)
}

if value is Just(v) {
    print(v)
}
```

Use `is` for a single case and `match` for two or more.

## Recursive Sums

```haze
type Expr =
    | Number(value i32)
    | Add(left Expr, right Expr)
    | Multiply(left Expr, right Expr)

fn evaluate(expr Expr) i32 => match expr {
    Number(value) => value
    Add(left, right) => evaluate(left) + evaluate(right)
    Multiply(left, right) => evaluate(left) * evaluate(right)
}
```

A recursive value must eventually reach a variant that does not recurse.

## Enums

The keyword `enum` appears after the type name.

```haze
type Color enum {
    Red
    Green
    Blue
}

type Direction enum {
    North
    East
    South
    West
}
```

Variants are accessed through the type name with `.`.

```haze
const colour = Color.Green
const direction = Direction.North
```

An enum is an unmanaged scalar with no payload. Values of the same enum type can be compared with `==`.

## Matching an Enum

An enum pattern may use the bare variant name or the qualified form.

```haze
fn code(colour Color) i32 => match colour {
    Red => 1
    Green => 2
    Blue => 3
}
```

```haze
if colour is Green {
    print("go")
}
```

An enum match that omits a variant and has no wildcard is rejected.

## Printing and Equality

Sum types, `Option`, and `Result` can be interpolated but not printed directly. Enums can be interpolated. `print` accepts integers, floats, booleans, runes, and strings.

```haze
print($"colour = {colour}")
print($"result = {Some(5)}")
```

Sum values do not support `==`. Write a function or trait implementation that matches both values.

```haze
trait Eq {
    fn eq(x, y Self) bool
}

impl Expr of Eq {
    fn eq(a, b Self) bool => match a {
        Number(x) => match b {
            Number(y) => x == y
            _ => false
        }
        _ => false
    }
}
```

A real implementation must recurse through every variant.

## Choosing a Type

| Type           | Payload                | Managed | Equality     | Typical use                                 |
| -------------- | ---------------------- | ------- | ------------ | ------------------------------------------- |
| Enum           | None                   | No      | `==`         | Mode, direction, colour, status label       |
| Sum            | Per variant            | Yes     | User-defined | Syntax tree, domain event, protocol message |
| `Option[T]`    | One value              | Yes     | No           | A value that may be absent                  |
| `Result[T, E]` | Success or error value | Yes     | No           | An operation that may fail                  |

## Collector

A sum value is allocated at construction; its tag and fields are initialized before publication. The collector traces the value while reachable. Cycles are collected because the collector traces rather than counts references. The tag is not accessible; use `match` or `is`.
