# Security policy

## Supported versions

Only the latest release gets security fixes. Fixes ship as a new release,
not as patches to older ones.

## Reporting a vulnerability

Please do not open a public issue. Report it privately through GitHub:
[Security > Report a vulnerability](https://github.com/samrosso/loom-daw/security/advisories/new).

Include:

- the Loom version, from Help > About Loom;
- what an attacker can do, and what they need first;
- steps to reproduce, with any project, preset or other file that
  triggers it.

Loom has one maintainer. You should get a first answer within 7 days. A
fix and an advisory follow once the issue is confirmed. You will be
credited in the advisory unless you ask not to be.

## Scope

In scope:

- Harm caused by opening a crafted `.loomproj` project or preset file,
  other than what the plugins it names do.
- The bridge between the interface and the engine, for example a way for
  content to reach native calls it should not.
- The installer and the portable build, for example a file written or
  replaced outside the install folder.
- The release pipeline and the published downloads.

Out of scope:

- VST3 and CLAP plugins run native code with your user's rights. That is
  how plugin hosting works. Running plugins in a separate process
  protects the session from a crash. It is not a security sandbox.
- A project that loads a malicious plugin already installed on the
  machine.
- Bugs in third-party plugins themselves.
