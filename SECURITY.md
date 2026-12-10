# Security Policy

## Project status

Tureen is **pre-release**. There is no released runtime, CLI or SDK yet, so
there are no supported versions. Reports are welcome now against the code
on the `main` branch and against the specifications (a flaw in a security
design is a valid report). No independent security audit has been done yet
([audit scope](specs/security/AUDIT_SCOPE.md)).

| Version | Supported |
|---|---|
| No releases yet | Reports against `main` and the specifications welcome |

Once releases exist, the latest minor release line and, after 1.0, the previous
minor line will receive security fixes. The policy will be updated with the
first release.

## Reporting a vulnerability

**Do not open a public issue for security problems.**

Use GitHub's private vulnerability reporting ("Report a vulnerability" under the
repository's **Security** tab). If that is unavailable, use the private contact
channel listed in [GOVERNANCE.md](GOVERNANCE.md#contact).

Please include:

- affected component (runtime, CLI, SDK, plugin, dev bridge, MCP server, spec),
- version or commit,
- platform and WebView version,
- reproduction steps or proof of concept,
- impact as you understand it.

## What to expect

| Step | Target |
|---|---|
| Acknowledgement | within 3 business days |
| Initial assessment | within 10 business days |
| Fix or mitigation plan | depends on severity; critical issues are prioritized over all other work |
| Disclosure | coordinated with the reporter, normally within 90 days |

Fixed vulnerabilities are published as GitHub Security Advisories with a CVE when
applicable, and listed in [CHANGELOG.md](CHANGELOG.md).

## Scope

In scope:

- the native runtime and its IPC bridge,
- permission and capability enforcement,
- the update and runtime-download verification chain,
- the development bridge, inspector, MCP server and device pairing protocol,
- the CLI and official plugins,
- official templates.

Out of scope:

- vulnerabilities in the operating system WebView engine itself (report them to
  the vendor; we will still help coordinate if Tureen makes them reachable),
- applications built with Tureen, unless the cause is in Tureen,
- issues requiring a compromised development machine or a malicious plugin the
  developer chose to install, unless Tureen claims to defend against it.

The threat model is documented in
[specs/security/SECURITY_MODEL.md](specs/security/SECURITY_MODEL.md) and
[specs/security/DEVELOPMENT_SECURITY.md](specs/security/DEVELOPMENT_SECURITY.md).

## Safe harbor

We will not pursue legal action against researchers who act in good faith,
avoid privacy violations and service disruption, and give us reasonable time to
respond before disclosure.
