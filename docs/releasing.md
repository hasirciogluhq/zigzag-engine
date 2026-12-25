# Releasing

Versions are [semver](https://semver.org), tags are `vX.Y.Z` or `vX.Y.Z-rc.N`. [release-please](https://github.com/googleapis/release-please) does the bookkeeping:

1. Commits on `main` start with a type: `feat:`, `fix:`, `perf:`, `build:`, `docs:` appear in the changelog; `ci:`, `test:`, `refactor:`, `chore:` do not. `!` after the type (`feat!:`) marks a change that breaks callers.
2. `.github/workflows/release.yml` keeps a release pull request open with the next version and `CHANGELOG.md`.
3. Merging that pull request tags the version, makes the GitHub release, runs the tests, builds the SDK archives ([sdk.md](sdk.md)) and attaches them.

The version is in `.release-please-manifest.json`, `xmake.lua` and `packages/z/zigzag-engine/xmake.lua`. release-please writes all three; nobody edits them by hand.

## Release candidates

While the version is a candidate, each release raises its number (`1.0.0-rc.1` → `1.0.0-rc.2`). To pick a version, for example to leave the candidates, push a commit with this footer:

```
git commit --allow-empty -m "chore: release 1.0.0" -m "Release-As: 1.0.0"
```

After `1.0.0`, remove `versioning`, `prerelease` and `prerelease-type` from `release-please-config.json`; otherwise the next release is a candidate again.

## Checks

`.github/workflows/build.yml` runs for every pull request, push to `main` and release:

| Job | What it does |
| --- | --- |
| `test` | Unit and end-to-end tests on Linux and Windows. The machines have no GPU: tests that draw are skipped. macOS is not in CI: run `xmake test` on a Mac before a release |
| `sdk` | Makes the Linux and Windows archives, unpacks them elsewhere and builds and runs `src/tests/sdk` with xmake, CMake, MSBuild and pkg-config |

GitHub runs no workflows on the pull request release-please opens (it uses the workflow's own token). The same commits were checked on `main`.

A failed upload after a release: `gh run rerun <run> --failed`.
