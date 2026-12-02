#!/bin/sh
# Builds WebCamDroid.app (with its Camera Extension) into macos/dist/.
#
#   ./build-app.sh             signed release build
#   ./build-app.sh --install   ...and copy it to /Applications, where macOS allows installing the camera
#   UNSIGNED=1 ./build-app.sh  no signing (CI; the camera can't be installed from this build)
#
# Signing uses Xcode's automatic signing: your Apple Developer team must be signed in
# to Xcode (Settings → Accounts). The team is taken from DEVELOPMENT_TEAM, or from your
# "Apple Development" certificate. Xcode creates the provisioning profiles as needed.
set -e
cd "$(dirname "$0")"

INSTALL=0
[ "$1" = "--install" ] && INSTALL=1

command -v xcodegen >/dev/null && xcodegen generate --quiet

if [ -n "$UNSIGNED" ]; then
    set -- CODE_SIGNING_ALLOWED=NO
else
    if [ -z "$DEVELOPMENT_TEAM" ]; then
        DEVELOPMENT_TEAM=$(security find-certificate -c "Apple Development" -p 2>/dev/null \
            | openssl x509 -noout -subject 2>/dev/null | sed -n 's/.*OU *= *\([A-Z0-9]*\).*/\1/p')
    fi
    if [ -z "$DEVELOPMENT_TEAM" ]; then
        echo "No Apple Developer team found. Set DEVELOPMENT_TEAM=<team id> or sign in to Xcode." >&2
        exit 1
    fi
    set -- DEVELOPMENT_TEAM="$DEVELOPMENT_TEAM" -allowProvisioningUpdates -allowProvisioningDeviceRegistration
fi

xcodebuild -project WebCamDroid.xcodeproj -scheme WebCamDroid -configuration Release \
    -derivedDataPath .build/xcode -quiet build "$@"

rm -rf dist/WebCamDroid.app
mkdir -p dist
cp -R .build/xcode/Build/Products/Release/WebCamDroid.app dist/
echo "Built dist/WebCamDroid.app"

if [ "$INSTALL" = 1 ]; then
    pkill -x WebCamDroid 2>/dev/null || true
    rm -rf /Applications/WebCamDroid.app
    cp -R dist/WebCamDroid.app /Applications/
    echo "Installed /Applications/WebCamDroid.app"
    open /Applications/WebCamDroid.app
fi
