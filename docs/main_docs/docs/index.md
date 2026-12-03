---
title: Haze
description: A design-by-contract language with a precise Immix collector, sum types, traits, and functional ergonomics in an imperative syntax.
---

Haze is a statically typed, contract-first language designed around three commitments: a program's
obligations should be written next to its code, memory should be reclaimed without ceremony, and
functional composition should be available without abandoning imperative control flow. Contracts,
refinement types, and type invariants are ordinary parts of the language, not ad-hoc annotations bolted
onto a runtime.


- [Why Haze exists](getting-started/why-haze.md)
- [Installation](getting-started/installation.md)
- [First program](getting-started/first-program.md)
- [Tour of the language](getting-started/language-tour.md)

The reference chapters cover the:

- [Type system](types/overview.md)
- [Contracts](contracts/overview.md)
- [Command-line tool](reference/cli.md)

The chapter that matters most is [Writing Idiomatic Haze Code](idiomatic/index.md): it explains the design-by-contract discipline and the functional-imperative style that the rest of the language is built to support.
