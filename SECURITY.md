# Security Policy

## Scope and intended use

Axle is a control-plane framework for ECU intra-domain / cross-domain communication.

- TLS/mTLS is available (`AXLE_WITH_TLS`, OpenSSL ≥3.0); business authentication via `srv.use(...)`.
  `allow_cidr` is network filtering, **not** authentication.
- To cross a trust boundary, enable TLS/mTLS and add business authentication.
- Package signing, anti-rollback, and secure install are the **business service's** responsibility,
  not Axle's.

## Reporting a vulnerability

Please report suspected vulnerabilities **privately** via GitHub Security Advisories
("Report a vulnerability" on the repository's Security tab), or contact the maintainer directly.
Do **not** open public issues for vulnerabilities. Include reproduction steps and affected versions.
We aim to acknowledge within a few days and coordinate a fix + disclosure.
