# Incremental packaging

`tools/package.ps1` retains native outputs independently in
`build/package/native/webview2` and `build/package/native/cef`. Both editions still
run their package-content checks and archive hash verification. `-SkipBuild` uses
these package-specific outputs; build each edition here before using it.
With `-Backend both`, the packager uses the first edition's browser broker in
both archives. The broker code is shared, but each native build embeds its own
PDB path. A single-edition run packages that edition's broker.

`tools/build-papyrus.ps1` reuses a successful PEX only when all script/import and
compiler-directory contents match and the output hash is intact. Both editions
therefore share one compilation. `-Force` requests a fresh compilation.

Run `pwsh -NoProfile -File tests/package/test-workflow-cache.ps1` for the cache's
failure and invalidation regression checks. No game or browser is launched.

## Deferred CEF staging optimization

The [CEF staging target](../tools/cef_host/CMakeLists.txt) recreates its runtime
directory on every build, which also removes obsolete SDK files. In the November
30 measurement, copying 240 files (410 MiB) took 1.36 seconds. Revisit incremental
staging if developer or CI timings show this copy materially delays builds. Any
replacement must still remove obsolete files and pass runtime manifest verification.
