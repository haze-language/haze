---
title: Maps
description: Map literals, lookup, insertion, removal, ordering, key types, aliasing, and performance.
---

A map is a managed, mutable collection from unique keys to values with type `Map[K, V]`. Lookup is hash-based, and keys keep their insertion order.

## Creating a Map

A map literal uses `key: value` pairs. An empty map is written `[:]`.

```haze
var scores Map[str, i32] = ["ada": 10, "grace": 20]
var empty Map[str, i32] = [:]
```

Unlike list literals, map literals use a colon between each key and value. `[]` is still an empty list.

An empty map needs a contextual key and value type from a declaration annotation, function parameter, return type, or record field.

```haze
var values Map[i32, str] = [:]

fn no_entries() Map[str, i32] => [:]

fn count(entries Map[str, i32]) i32 => entries.len
```

Non-empty literals infer both types from their pairs.

```haze
const ages = ["ada": 36, "grace": 85]       // Map[str, i32]
const totals = [1: 10, 2: 20]               // Map[i32, i32]
```

Duplicate keys in a literal are allowed. The last value wins, and the key keeps the position of its first occurrence.

```haze
const scores = ["a": 1, "b": 2, "a": 3]
print(scores.len)       // 2
print(scores["a"])      // 3
```

## Key Types

Map keys must be hashable values:

- integers
- `f64`
- `bool`
- `rune`
- enums
- `str`

`str` keys are compared by content, not by reference. Records, lists, sums, `Option`, `Result`, closures, `ptr`, and `cstr` cannot be map keys.

Values may be any non-`void` type except extern records.

## Reading and Writing

Indexing reads a value. The key expression must be assignable to the map's key type.

```haze
var scores Map[str, i32] = ["ada": 10]
print(scores["ada"])    // 10
```

A missing key aborts, just like an out-of-range list index. Use `get` when the key may be absent.

```haze
if scores.get("nobody") is None {
    print("missing")
}
```

Index assignment inserts or overwrites.

```haze
scores["grace"] = 20    // insert
scores["ada"] = 11      // overwrite; position is unchanged
```

Map mutation requires a mutable map binding. Index reads, `get`, `has`, `keys`, and `values` work through a `const` binding.

## Operations

| Operation          | Syntax                     | Result                | Notes                                      |
| ------------------ | -------------------------- | --------------------- | ------------------------------------------ |
| Length             | `m.len`                    | `i32`                 | Number of live entries                     |
| Index read         | `m[key]`                   | `V`                   | Aborts when the key is missing             |
| Insert or overwrite| `m[key] = value`           | `void`                | Overwrite keeps the original position      |
| Checked lookup     | `m.get(key)`               | `Option[V]`           | Missing key returns `None`                 |
| Presence           | `m.has(key)`               | `bool`                | `m.contains(key)` is a synonym             |
| Remove             | `m.remove(key)`            | `Option[V]`           | Mutates the map; missing key returns `None`|
| Keys               | `m.keys()`                 | `List[K]`             | Snapshot in insertion order                |
| Values             | `m.values()`               | `List[V]`             | Snapshot in insertion order                |
| Direct iteration   | `for key in m`             | `K`                   | Visits keys in insertion order             |

`remove` deletes the entry. If the key is inserted again later, it appears at the end.

```haze
var m Map[str, i32] = ["a": 1, "b": 2, "c": 3]
m.remove("b")
m["b"] = 4

for key in m {
    print(key)          // a, c, b
}
```

`keys` and `values` return new lists. Mutating the map after calling either method does not change the returned list.

```haze
const before = m.keys()
m["d"] = 5
print(before.len)       // does not include "d"
```

## Aliasing

A map is a managed reference. Assignment copies the reference, so two bindings can observe the same mutations.

```haze
var first Map[str, i32] = ["a": 1]
var second = first

second["b"] = 2
print(first.len)        // 2
print(first["b"])       // 2

first.remove("a")
print(second.get("a"))  // None
```

Rebinding one variable does not affect the other.

```haze
second = ["x": 9]
print(first.len)        // 1
print(second.len)       // 1
```

Map values follow the same rules as other Haze values. Scalar values are copied, while records, lists, other maps, and closures are stored as references.

## Lists and Other Containers as Values

Lists, maps, records, and closures may be stored as map values. Empty list values need a contextual type from the map's value type.

```haze
var groups Map[str, List[i32]] = ["a": [], "b": [1, 2]]
groups["c"] = []
groups["a"] += [3, 4]       // append through the map entry
groups["b"][0] = 9          // mutate the stored list
```

Compound assignment works on map entries using the same rules as variables: lists support `+=`, strings support `+=`, and integer values support the usual arithmetic compound operators.

```haze
var counters Map[str, i32] = ["hits": 1]
counters["hits"] += 1

var labels Map[str, str] = ["name": "Ada"]
labels["name"] += " Lovelace"
```

Nested containers are managed normally.

```haze
var index Map[str, List[Map[str, i32]]] = [:]
index["accounts"] = []
index["accounts"] += [["balance": 10]]
```

## Performance

The builtin map uses an open-addressing hash table with amortized constant-time lookup, insertion, and removal.

- `get`, `has`, `m[key]`, and writes are O(1) on average.
- `len` is O(1).
- `keys`, `values`, and direct iteration are O(n).
- Growth is amortized: the map allocates new storage occasionally and copies existing entries.
- Removal does not shift entries, so positions of remaining keys are stable.

Use a map when keys are naturally hashable and lookup should not scan the collection. Use a list when order by index is the main operation, or when keys are not hashable values.

## Memory and Collection

Maps are traced by the collector. Any managed values stored as map values stay alive while the map is reachable. Removing an entry may make its value unreachable, after which it can be reclaimed normally.

Like lists, a map can be shared between aliases. Treat mutable shared state deliberately and prefer replacing whole values when a function's contract describes an immutable result.
