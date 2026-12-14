# Contributing to Axle

Thanks for your interest! Axle is a small, bounded-concurrency C++17 HTTP framework for embedded
control-plane services.

## Developer Certificate of Origin (DCO)

We use the DCO (no CLA). Sign off every commit:

```
git commit -s -m "your change"
```

This adds `Signed-off-by: You <you@example.com>`, certifying you have the right to submit the work
under the project's Apache-2.0 license. See https://developercertificate.org/.

## Build & test

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
ctest --test-dir build --output-on-failure
```

Tests: unit (`tests/unit`), integration (client/plugin), soak (`tests/soak`), architecture probes
(`tests/spike`). Please add tests for new behavior.

## Ground rules (CI-enforced)

- **C++17**, no C++20 coroutines in v1; exceptions never cross the framework boundary.
- **No raw `std::thread` in business code** — use execution groups (`tools/ci/check_no_raw_thread.sh`).
- Public headers must not leak httplib/fmt types.
- Keep the core portable: POSIX + C++17 std only; platform specifics live in adapters.
- Bounded everything: new resources need a cap and a defined full-behavior.

## Style

- Match surrounding code; `-Wall -Wextra` clean.
- Small, orthogonal changes; update docs (README / USER_GUIDE / DEPLOYMENT, EN + 中文) when behavior
  changes.

## Reporting bugs / security

Open an issue for bugs. For security issues, see [SECURITY.md](SECURITY.md) (do not file public issues
for vulnerabilities).
