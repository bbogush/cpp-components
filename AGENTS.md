# Agent Instructions

## General Rules

- Follow existing project architecture and conventions.
- Prefer algorithms and containers from the standard library or a library the project already uses
  over custom implementations, unless a benchmark shows the difference matters (for example,
  `std::ranges::sort` over a counting sort, `std::ranges::transform` or `std::ranges::any_of` over a
  hand-written loop).
- Implement a well-known algorithm or data structure as a reusable generic component, in its
  standard terms. Keep the project's meaning in a thin layer that uses it.
- Follow design documents in doc/design if available. Update design documents if implementation and
  design diverge or new functionality added.
- Follow [CODE_STYLE.md](CODE_STYLE.md) for all C++ code. Key rules to check before writing any C++:
  - Header guards: `#ifndef`/`#define`/`#endif`, never `#pragma once`.
  - Rule of Five: declaring any of the five special members requires declaring all five.
  - Comments: only for non-obvious functionality; explain **why**, not **what**.
  - Do not add trailing underscores `_` for data members.
  - Do not prefix fixed-width integer and size types with `std::`: use `uint8_t`, `uint64_t`,
    `size_t`, not `std::uint8_t`, `std::uint64_t`, `std::size_t`.
  - Functions that can fail return `std::error_code`, including internal helpers; never `bool`
    true/false for success/failure (`bool` is for predicates only). See
    [Return Values](CODE_STYLE.md#return-values).
- In comments and documentation, write short separate sentences. Do not join clauses with
  semicolons.
- Make only changes necessary to fulfill the task. Avoid unrelated refactoring.
- Update tests and documentation when required by the changes.
- If requirements are ambiguous, ask before guessing.
- If a tool, package, or permission the task needs is missing or blocked (for example `perf` blocked
  by `kernel.perf_event_paranoid`), stop and ask the user to install or enable it. Name the exact
  command. Do not fall back to a weaker workaround without asking, and do not run `sudo` yourself.

## Workflow

For non-trivial changes (new component or interface, change across modules, threading or ownership
decisions), work in stages and stop for review between them. Small, local fixes can go straight to
implementation.

1. **Design.** Propose a short design before writing code: components and files, public interfaces
   (signatures), ownership and threading, blocking vs. asynchronous behavior, error handling, test
   plan, and open questions with a recommendation. Wait for approval.
2. **Initial implementation.** Implement the approved design with its tests. Validate with the
   `tests` preset only, then summarize the result and ask for review.
3. **Review iterations.** Apply feedback. Keep validating with the `tests` preset only; run a single
   test binary or a `--gtest_filter` when that is enough.
4. **Final validation.** When the change is approved, or before committing, run all checks from
   [CONTRIBUTING.md](CONTRIBUTING.md) once: `format-check`, `tests`, `tests-asan`, `tests-tsan`,
   `tests-valgrind-memcheck`, `tests-coverage-report`, `clang-tidy`, and `cppcheck`. Report the
   results per preset. `clang-tidy` and `tests-valgrind-memcheck` take minutes; run them in the
   background alongside the others.

## Testing and Validation

- Use the CMake presets documented in [README.md](README.md).
- Do not run slow presets (sanitizers, Valgrind, coverage, clang-tidy, cppcheck) on code that is
  still under review; run them in the final validation stage.

## Git Operations

- Follow [CONTRIBUTING.md](CONTRIBUTING.md) for commit and pull request conventions.
- Create commits, push changes, or open pull requests only when explicitly asked.
- Do not add Co-Authored-By line.
