# Making a release

For maintainers. Pushing a version tag makes GitHub Actions build the Android
app, the Ubuntu package and the Windows installer, and publish them as a GitHub
release ([.github/workflows/release.yml](.github/workflows/release.yml)):

| File | Built from |
|------|------------|
| `webcamdroid-<version>.apk` | `android/`, signed with the release key |
| `webcamdroid_<version>_amd64.deb` | `linux/` |
| `WebCamDroid-<version>-setup.exe` | `windows/`, signed once SignPath is set up |

The macOS app isn't published yet: that needs Developer ID signing and
notarization from an Apple Developer Program team.

## 1. Set the version

Use one version for every platform. Change it in a pull request:

| File | What to change |
|------|----------------|
| `android/app/build.gradle` | `versionName`, and raise `versionCode` by one (phones won't update otherwise) |
| `linux/webcamdroid.c` | `VERSION` |
| `linux/webcamdroid-gui` | `VERSION` (the `.deb` takes its version from here when built locally) |
| `macos/project.yml` | `MARKETING_VERSION`, and raise `CURRENT_PROJECT_VERSION` by one; then run `xcodegen generate` so `WebCamDroid.xcodeproj` matches |

The Windows app reads `versionName` from `build.gradle`, so it needs no change.

## 2. Tag it

After the version pull request is merged:

```sh
git switch main && git pull
git tag v1.1.0 && git push origin v1.1.0
```

The tag must match `versionName`, or the release workflow stops. The release
notes are generated from the merged pull requests; edit them on GitHub
afterwards if needed.

## Android signing

Release APKs are signed with a key kept outside the repository. Every update
must be signed with the same key, so keep a backup of the keystore and its
password. Gradle reads it from `~/.gradle/gradle.properties`:

```properties
webcamdroid.keystore.file=/path/to/release.jks
webcamdroid.keystore.password=...
webcamdroid.key.alias=webcamdroid
webcamdroid.key.password=...
```

CI uses the `WEBCAMDROID_KEYSTORE_FILE`, `WEBCAMDROID_KEYSTORE_PASSWORD`,
`WEBCAMDROID_KEY_ALIAS` and `WEBCAMDROID_KEY_PASSWORD` environment variables
instead, and refuses to build a release without them. The release workflow
takes them from the repository secrets `WEBCAMDROID_KEYSTORE_BASE64`,
`WEBCAMDROID_KEYSTORE_PASSWORD` and `WEBCAMDROID_KEY_PASSWORD` and the variable
`WEBCAMDROID_KEY_ALIAS`, and checks the APK's certificate against the expected
one. Without a key, local release builds fall back to the debug key, with a
warning.

## Ubuntu package

Set the repository variable `DEB_MAINTAINER` (for example
`Your Name <you@example.org>`) to put your contact in the package. To build the
package locally, run `linux/packaging/build-deb.sh`; it writes
`linux/dist/webcamdroid_<version>_<arch>.deb`.

## Windows signing

Windows releases are to be signed through the SignPath Foundation program for
open source projects. Until `SIGNPATH_ORGANIZATION_ID` is set, releases publish
the installer unsigned. The one-time setup is in
[windows/README.md](windows/README.md#signing-releases).
