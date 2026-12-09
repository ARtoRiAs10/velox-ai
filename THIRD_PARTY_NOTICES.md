# Third-Party Notices

This file records third-party code and assets used by Velox-AI, with the result
of a review of the tracked repository contents.

## Vendored source and assets

No vendored third-party C source files, libraries, dashboard JavaScript, CSS,
fonts, or copied images were found in the tracked repository. The dashboard in
`include/ui_assets.h` is original first-party HTML/CSS/JavaScript and uses only
system font names; it fetches no external scripts, styles, or fonts.

`docs/demo.gif` is a generated recording of `demo/run_demo.sh`; it contains no
third-party code or assets.

## Build and runtime dependencies

These are not vendored in the repository, but they are linked or used when
building or running Velox-AI:

| Component | License | Notes |
|---|---|---|
| OpenSSL 3.x | Apache-2.0 | Optional TLS support (`USE_TLS=1`); Apache-2.0 is compatible with AGPL-3.0. |
| musl libc | MIT | Used by the static Alpine build; not vendored. |
| glibc | LGPL-2.1-or-later | Used by the default dynamically linked build; not vendored. |
| pthreads / system C library | System-specific | Provided by the platform; not vendored. |

## CI-only GitHub Actions

The workflows under `.github/workflows/` reference GitHub Actions maintained by
third parties (`actions/checkout`, `actions/upload-artifact`,
`actions/download-artifact`, `docker/setup-qemu-action`, and
`softprops/action-gh-release`). These actions are fetched by GitHub at CI run
time and are not redistributed with Velox-AI. Their licenses are governed by
their respective upstream repositories.

## Compatibility review

No third-party component was found whose license is incompatible with
AGPL-3.0-only. The only license that requires explicit attention is OpenSSL
3.x, which is Apache-2.0 and compatible with AGPL-3.0.

No third-party component with an undetermined license was found in the tracked
repository contents.
