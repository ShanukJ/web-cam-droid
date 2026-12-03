# Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/),
certificate by [SignPath Foundation](https://signpath.org/).

> **Status:** signing through SignPath Foundation is waiting for the project's
> approval. Until then, Windows releases are published unsigned.

## What is signed

The Windows release files published on this repository's
[Releases](https://github.com/ShanukJ/web-cam-droid/releases) page:

- the installer, `WebCamDroid-<version>-setup.exe`
- the files it installs: `WebCamDroid.exe` and the virtual camera
  `WebCamDroidCamera.dll` (64-bit and 32-bit)

They are built from this public repository by GitHub Actions on GitHub-hosted
runners ([release workflow](.github/workflows/release.yml)) and signed only for
releases made from a version tag. Nothing built elsewhere, and no third-party
binary, is signed with this certificate. The Android app is signed separately
with the project's own key.

## Team roles

| Role | Members |
|------|---------|
| Committers and reviewers | [@ShanukJ](https://github.com/ShanukJ) |
| Approvers | [@ShanukJ](https://github.com/ShanukJ) |

Every change is reviewed before it is merged ([CODEOWNERS](.github/CODEOWNERS)),
and every signing request is approved by an approver in SignPath. Team members
use multi-factor authentication for GitHub and SignPath.

## Privacy policy

This program will not transfer any information to other networked systems
unless specifically requested by the user or the person installing or
operating it.

WebCamDroid connects only to the user's own phone running the WebCamDroid app:
over USB through `adb`, or on the local network, where it listens for the
phone's discovery broadcast. The camera video goes from the phone to this
computer and on to the video apps the user chooses. Nothing is sent to the
project or to any other server.

## Reporting

To report a signed file that doesn't come from this project, or any other
security problem, see [SECURITY.md](SECURITY.md).
