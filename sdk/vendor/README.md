# OSF Settings SDK (vendored)

These five headers come from the September 29, 2026 OSF Settings SDK.
[Upstream revision `ed635f2`](https://github.com/ozooma10/osf-settings-slim/commit/ed635f25996308c6112a26890207ab0186ccb663)

| Header | ABI |
| --- | --- |
| `OSFSettings.h` | settings 1.0 |
| `OSFSettingsRegistry.h` | registry payloads for settings 1.0 |
| `OSFSettings_Providers.h` | providers 1.0 (required for legacy settings) |
| `OSFSettings_Diagnostics.h` | diagnostics 1.0 |
| `OSFSettings_Launcher.h` | launcher 1.0 (optional) |

Use `#include "vendor/OSFSettings.h"` with `sdk/` on the include path. Copy the
headers unchanged when updating. OSF Settings implements these interfaces. OSF UI
owns the legacy adapter.

## OSF UI 2.1 release pairing

Both browser editions require **OSF Settings 1.2.0 or a compatible newer release**.
The October 22 candidate record pins the production 1.2.0 archive built from
`a8e3226c`. Its five SDK headers match these copies after line-ending normalization.
[October 22 candidate record](../../packaging/release-2.1.md)

The runtime requires settings and diagnostics ABI 1.0. With launcher ABI 1.0,
OSF UI receives a request ID through `OpenFn` and passes `Complete` a callback
that opens the view after Settings closes.
Direct view opens work without the launcher. Launcher results use the shared
`OSFSettings::API::Status` codes, including `UnknownLauncher` and `UnknownLaunchRequest`.

The October 19 candidates used Settings 1.1.2 at `6de2876b`. The dated record
identifies the exact archive, loaded DLL and game results.
[October 19 acceptance record](../../packaging/release-2.1-2026-10-19.md)

### Historical 2.0 pairing

OSF UI 2.0 release testing selected the five headers from Settings 1.0.0 at
`a7ffa18`. Earlier development DLLs reused the same product and ABI versions
with different layouts. Use the pinned revision to identify that pairing.
[Upstream Settings 1.0.0 revision](https://github.com/ozooma10/osf-settings-slim/commit/a7ffa1860beab086414c02d1037b283c20031f29)
