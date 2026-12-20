# nlohmann/json (vendored single header)

- Library: JSON for Modern C++, single-header distribution `json.hpp`
- Version: v3.12.0 (tag `v3.12.0`, header says `version 3.12.0`)
- Upstream: https://github.com/nlohmann/json
- License: MIT (see `LICENSE.MIT` in this directory; the header also carries
  `SPDX-License-Identifier: MIT` and `Copyright (c) 2013-2025 Niels Lohmann`)
- Retrieved: 2026-12-20
- Local file: `json.hpp`, 953436 bytes, unmodified
- SHA-256: `AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63`

The same SHA-256 was obtained from both upstream locations:

- https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp
- https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp

`LICENSE.MIT` was retrieved from
https://raw.githubusercontent.com/nlohmann/json/v3.12.0/LICENSE.MIT
(SHA-256 `46A65CFFD1EA955132D95A8DD921640714A8D6B537D2E4E482D31145AE95B603`).

This copy is used only by the `captraw_rpc` target in `core/rpc/` through a
SYSTEM include path. It does not change `native/`, which keeps its own
`find_package(nlohmann_json REQUIRED)` dependency.
