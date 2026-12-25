# Contributing to zigzag

Thanks for helping. By taking part you agree to the [Code of Conduct](CODE_OF_CONDUCT.md).

## Before you start

- Read [docs/architecture.md](docs/architecture.md) and [docs/conventions.md](docs/conventions.md).
- For anything larger than a small fix, open an issue first and describe what you want to change.

## Making a change

1. Build and run the tests before you touch anything: `xmake f -m debug && xmake build && xmake test`.
2. Keep the change small and about one thing. Do not mix moving files with changing behaviour.
3. Add tests ([docs/testing.md](docs/testing.md)): a unit test for plain code, an end-to-end test for anything behind a module interface.
4. Run `xmake test` again. Tests that need a display or a sound device are skipped on machines without one; say so in the pull request if they did not run.
5. Update the page under `docs/` that describes what you changed.

## Rules that reviews check

- The engine contains no game rules and includes nothing from a game.
- Every component is a shared library behind an interface; modules never link each other.
- No backward-compatibility layers: change the API, delete the old one, fix every caller.
- Interface versions stay at `001`.
- C++26, the naming table in [docs/conventions.md](docs/conventions.md), log macros instead of printing.

## Commits and pull requests

- Short commit messages that say what changed, starting with a type: `feat:`, `fix:`, `perf:`, `build:`, `docs:`, `refactor:`, `test:`, `ci:` or `chore:`. The version and the changelog are made from them ([docs/releasing.md](docs/releasing.md)).
- In the pull request, say what changed, why, and how you tested it.

## License

Contributions are accepted under the [Apache License 2.0](LICENSE).
