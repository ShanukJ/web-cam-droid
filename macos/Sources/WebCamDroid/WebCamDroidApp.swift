import AppKit
import SwiftUI
import WebCamDroidCore

let appVersion = "1.0.2"

@main
struct WebCamDroidApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @StateObject private var model = AppModel()

    var body: some Scene {
        Window("WebCamDroid", id: "main") {
            ContentView()
                .environmentObject(model)
                .frame(minWidth: 780, minHeight: 460)
        }
        .defaultSize(width: 960, height: 560)
        .commands {
            CommandGroup(replacing: .newItem) {}
            CommandMenu("Camera") {
                Button(model.isRunning ? "Stop" : "Start") { model.toggle() }
                    .keyboardShortcut("r")
                Button("Switch Camera") { model.switchCamera() }
                    .keyboardShortcut("k")
                    .disabled(!model.isLive)
            }
        }

        // Closing the window keeps the app (and the camera) running here.
        MenuBarExtra {
            MenuBarContent().environmentObject(model)
        } label: {
            Image(systemName: model.isLive ? "video.fill" : "video")
        }
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationDidFinishLaunching(_ notification: Notification) {
        // Needed when run with `swift run` (no app bundle): show in the Dock and come to the front.
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        false
    }
}

struct MenuBarContent: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        Text(model.statusTitle)
        Divider()
        Button("Show WebCamDroid") {
            openWindow(id: "main")
            NSApp.activate(ignoringOtherApps: true)
        }
        Button(model.isRunning ? "Stop Camera" : "Start Camera") { model.toggle() }
        Button("Switch Camera") { model.switchCamera() }
            .disabled(!model.isLive)
        Divider()
        Button("Quit WebCamDroid") { NSApp.terminate(nil) }
            .keyboardShortcut("q")
    }
}
