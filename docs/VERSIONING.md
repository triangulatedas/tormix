# Versioning

Tormix versions look like **0.1.0 (build 38)**.

- **0.1.0** is semantic versioning, set by hand with a git tag `vX.Y.Z`:
  - major: saved files (layouts, rigs, instrument profiles) from before no longer load;
  - minor: new features;
  - patch: fixes only.

  It stays below 1.0 until the file formats are settled.
- **build 38** is the number of commits (`git rev-list --count HEAD`). It goes up with every commit and is never reset.

Both update by themselves on every build: `cmake/Version.cmake` runs each time and rewrites `libversion`'s generated `version.cpp` only when something changed, so nothing else recompiles. Without git, the version falls back to `project(VERSION)` in `CMakeLists.txt` and build 0.

The version is shown in:
- the Shortcuts window (next to the logo);
- `tormix --version`;
- `tormix-cli --version`.

In code it's `tormix::version()`, `tormix::build()` and `tormix::versionText()` from `tormix/version.hpp`.

## Making a release

```sh
git tag -a v0.2.0 -m "Tormix 0.2.0"
```

Also update `project(VERSION ...)` in `CMakeLists.txt`, the fallback, to match.
