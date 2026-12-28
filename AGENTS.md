# Repository Guidelines

## Project Structure & Module Organization

ClipSoul is a Windows clipboard-history application using C++20, Win32, Direct2D, and Windows SQLite. Shared logic builds as `clipsoul_core`; the desktop application builds as `clipsoul`.

- `include/ClipSoul/`: shared headers, generally paired with implementations in `src/`.
- `src/`: application, clipboard, persistence, and window code; `src/popup/` contains private popup helpers.
- `tests/`: unit tests and the custom test harness.
- `assets/`: application icons; `docs/`: screenshots, release notes, and design specifications.
- `CMakeLists.txt`: source lists, compiler settings, targets, and test registration.

## Build, Test, and Development Commands

Use Windows, Visual Studio 2022/MSVC, and CMake 3.25+. Run from the repository root:

```powershell
cmake -S . -B build
cmake --build build --config Release --target clipsoul
.\build\Release\clipsoul.exe
cmake --build build --config Release --target clipsoul_tests
ctest --test-dir build -C Release --output-on-failure
```

These configure the build, compile and launch the application, then compile and run tests. For direct test output, run `.\build\Release\clipsoul_tests.exe`.

## Coding Style & Naming Conventions

Follow surrounding C++20 code: four-space indentation, same-line opening braces, `#pragma once` headers, and the `ClipSoul` namespace. Use PascalCase for types and functions, snake_case for variables and fields, and descriptive filenames such as `HistoryStore.cpp`. Keep private helpers in anonymous namespaces. Preserve Unicode Windows APIs and wide strings. No repository-wide formatter or linter configuration is present.

## Testing Guidelines

Use `tests/TestHarness.h` with `TEST_CASE`, `REQUIRE`, and `REQUIRE_EQ`. Name files `<Module>Tests.cpp` and cases after observable behavior, such as `MultiPastePayloadCombinesTextAndLinksInListOrder`. Register new test files in `CMakeLists.txt`. Add regression coverage for behavior changes and run the suite; no numeric coverage threshold is configured. Manually verify affected popup, hotkey, and paste interactions.

## Commit & Pull Request Guidelines

Recent commits use `feat:`, `fix:`, `docs:`, `chore:`, and `release:` prefixes, often with Chinese descriptions. Keep commits focused. PRs should explain the behavior change, link relevant issues, record validation, and include screenshots for UI changes.

## Agent & Local Data Guidance

For structural queries, prefer the local CodeGraph index: `codegraph node "SendPaste"` or `codegraph impact "SendPaste" -d 2`. Use bare method names; `explore` ranks poorly here. Run `codegraph sync` when no live MCP server maintains the index. Worktrees need their own index. Keep generated builds, graph databases, clipboard databases, and cached clipboard content out of commits.
