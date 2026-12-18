# Third-Party Notices

Axle bundles the following third-party components (vendored under `third_party/`,
pinned commits in `third_party/VENDOR.md`). Each is under the MIT License.

## cpp-httplib

- Copyright (c) 2017 yhirose
- Source: https://github.com/yhirose/cpp-httplib
- Used as the HTTP/1.1 engine (single header). TLS support disabled (no OpenSSL).

## nlohmann/json

- Copyright (c) 2013-2022 Niels Lohmann
- Source: https://github.com/nlohmann/json
- Used for JSON codec and configuration parsing.

## fmt

- Copyright (c) 2012 - present, Victor Zverovich
- Source: https://github.com/fmtlib/fmt
- Used for log formatting (header-only mode).

---

## MIT License (applies to all components above)

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

---

## libcurl — external dependency (not vendored)

- Copyright (c) Daniel Stenberg and the curl contributors
- Source: https://curl.se
- License: the curl License (permissive, MIT-style; full text at
  https://curl.se/docs/copyright.html)
- Used as the client transport (unary, streaming, resumable download, SSE).
  Linked from the system package (Linux floor 7.68, `libcurl4-openssl-dev`) or
  built locally (Windows: `tools/build_curl_zig.sh`). Not bundled under
  `third_party/`; the rationale is in `docs/adr/0001-libcurl-dependency.md`.
