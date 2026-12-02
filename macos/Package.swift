// swift-tools-version:5.9
// WebCamDroidCore: the connection to the phone (protocol, USB via adb, Wi-Fi discovery).
// The app and its Camera Extension are in WebCamDroid.xcodeproj (generated from project.yml),
// which uses this package. Run the tests with ./test.sh.
import PackageDescription

let package = Package(
    name: "WebCamDroidCore",
    platforms: [.macOS(.v13)],
    products: [
        .library(name: "WebCamDroidCore", targets: ["WebCamDroidCore"]),
    ],
    targets: [
        .target(name: "WebCamDroidCore", path: "Sources/WebCamDroidCore"),
        .testTarget(name: "WebCamDroidCoreTests", dependencies: ["WebCamDroidCore"], path: "Tests/WebCamDroidCoreTests"),
    ]
)
