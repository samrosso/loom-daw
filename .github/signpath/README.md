# Code signing setup

Loom's releases are signed through the
[SignPath Foundation](https://signpath.org) open source program. The
release workflow (`.github/workflows/release.yml`) does the signing. It
stays off, and the assets stay unsigned, until the repository variable
`SIGNPATH_ORGANIZATION_ID` is set.

## One-time setup

1. Apply through <https://signpath.org>. The program needs an OSI licence,
   a published release, and the "Code signing policy" section in the
   README, which is already there.
2. Turn on multi-factor authentication for GitHub and for SignPath. The
   program requires it for every team member.
3. Install the SignPath GitHub App on the repository, as the SignPath
   onboarding describes, and add the GitHub trusted build system to the
   project.
4. In SignPath, create the project `loom-daw` with two artifact
   configurations. Paste the files in this folder:
   - slug `exe`: [exe.xml](exe.xml), the Loom.exe that goes into both
     downloads.
   - slug `installer`: [installer.xml](installer.xml), the Inno Setup
     installer.
5. Create the signing policy `release-signing`, with manual approval.
6. In the GitHub repository settings, add:
   - Secret `SIGNPATH_API_TOKEN`: an API token of a SignPath CI user that
     may submit to the policy.
   - Variable `SIGNPATH_ORGANIZATION_ID`.
   - Variables `SIGNPATH_PROJECT_SLUG` and `SIGNPATH_SIGNING_POLICY_SLUG`,
     only if you picked slugs other than `loom-daw` and `release-signing`.

## What a release run does

1. Builds and tests, then builds the ship exe.
2. Sends Loom.exe to SignPath and waits for an approver. The wait times out
   after an hour.
3. Packages the installer and the portable zip around the signed exe.
4. Sends the installer to SignPath and waits again.
5. Checks both signatures, rewrites `SHA256SUMS.txt`, attests the build
   provenance and drafts the GitHub release.

The uninstaller that Inno Setup writes at install time stays unsigned.
