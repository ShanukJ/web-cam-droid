import AppKit
import SwiftUI
import WebCamDroidCore

/// Main window: live preview on the left, settings on the right.
struct ContentView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        HStack(spacing: 0) {
            PreviewPane()
                .padding(16)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            Divider()
            SettingsPane()
                .frame(width: 320)
        }
    }
}

private struct PreviewPane: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        VStack(spacing: 12) {
            ZStack {
                RoundedRectangle(cornerRadius: 14)
                    .fill(model.preview != nil ? Color.black : Color(nsColor: .controlBackgroundColor))
                if let image = model.preview {
                    Image(decorative: image, scale: 1)
                        .resizable()
                        .interpolation(.medium)
                        .aspectRatio(contentMode: .fit)
                        .scaleEffect(x: model.mirror ? -1 : 1, y: 1)
                        .rotationEffect(model.rotate180 ? .degrees(180) : .zero)
                        .clipShape(RoundedRectangle(cornerRadius: 14))
                } else {
                    placeholder
                }
            }
            .aspectRatio(16.0 / 9.0, contentMode: .fit)
            .overlay(alignment: .topLeading) {
                if model.isLive { pill("LIVE", color: .red) }
            }
            .overlay(alignment: .bottomTrailing) {
                if let s = model.stats, let img = model.preview {
                    pill(String(format: "%d×%d · %.0f fps · %.1f Mbit/s", img.width, img.height, s.fps, s.megabitsPerSecond),
                         color: .black.opacity(0.6))
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)

            HStack {
                Button(action: model.toggle) {
                    Label(model.isRunning ? "Stop" : "Start", systemImage: model.isRunning ? "stop.fill" : "play.fill")
                        .frame(minWidth: 90)
                }
                .controlSize(.large)
                .keyboardShortcut(.defaultAction)
                Button(action: model.switchCamera) {
                    Label("Switch Camera", systemImage: "arrow.triangle.2.circlepath.camera")
                }
                .controlSize(.large)
                .disabled(!model.isLive)
            }
        }
    }

    private var placeholder: some View {
        VStack(spacing: 8) {
            if model.isRunning, case .error = model.state {
                Image(systemName: "exclamationmark.triangle").font(.system(size: 40)).foregroundStyle(.orange)
            } else if model.isRunning {
                ProgressView().controlSize(.large)
            } else {
                Image(systemName: "video.slash").font(.system(size: 40)).foregroundStyle(.secondary)
            }
            Text(model.statusTitle).font(.title3.weight(.semibold))
            if !model.statusDetail.isEmpty {
                Text(model.statusDetail)
                    .multilineTextAlignment(.center)
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: 380)
            }
        }
        .padding()
    }

    private func pill(_ text: String, color: Color) -> some View {
        Text(text)
            .font(.caption.weight(.semibold))
            .foregroundStyle(.white)
            .padding(.horizontal, 10)
            .padding(.vertical, 4)
            .background(color, in: Capsule())
            .padding(10)
    }
}

private struct SettingsPane: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        Form {
            VirtualCameraSection(installer: model.installer, accessDenied: model.cameraAccessDenied)

            Section("Connection") {
                Picker("Connect", selection: $model.mode) {
                    Text("Automatic").tag(ConnectionMode.auto)
                    Text("USB cable").tag(ConnectionMode.usb)
                    Text("Wi‑Fi").tag(ConnectionMode.wifi)
                }
                if model.mode == .wifi {
                    TextField("Phone IP", text: $model.host, prompt: Text("Find automatically"))
                        .onSubmit(model.applyHost)
                }
                Text(connectionHint).font(.caption).foregroundStyle(.secondary)
            }

            Section("Video") {
                Picker("Resolution", selection: $model.sizeTag) {
                    ForEach(AppModel.sizes, id: \.0) { w, h in
                        Text("\(w) × \(h)").tag("\(w)x\(h)")
                    }
                }
                Picker("Frame rate", selection: $model.fps) {
                    ForEach(AppModel.rates, id: \.self) { Text("\($0) fps").tag($0) }
                }
            }

            Section("Picture") {
                Toggle("Mirror", isOn: $model.mirror)
                Toggle("Upside down", isOn: $model.rotate180)
            }

            Section("App") {
                Toggle("Start camera when the app opens", isOn: $model.startOnOpen)
                Text("Closing the window keeps WebCamDroid running in the menu bar.")
                    .font(.caption).foregroundStyle(.secondary)
            }

            if let log = model.lastLog {
                Section("Last event") {
                    Text(log).font(.caption).foregroundStyle(.secondary).textSelection(.enabled)
                }
            }
        }
        .formStyle(.grouped)
    }

    private var connectionHint: String {
        switch model.mode {
        case .auto: return "Uses USB when the phone is plugged in with USB debugging on, otherwise Wi‑Fi."
        case .usb: return "Needs adb (brew install android-platform-tools) and USB debugging on the phone."
        case .wifi: return "The phone and this Mac must be on the same network."
        }
    }
}

/// Status of the Camera Extension, with the one action that fixes the current problem.
private struct VirtualCameraSection: View {
    @ObservedObject var installer: ExtensionInstaller
    let accessDenied: Bool

    var body: some View {
        Section("Virtual camera") {
            Label(title, systemImage: icon)
                .foregroundStyle(color)
            if let detail {
                Text(detail).font(.caption).foregroundStyle(.secondary)
            }
            switch installer.status {
            case .needsApproval:
                Button("Open System Settings") {
                    NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.LoginItems-Settings.extension")!)
                }
            case .failed, .unknown:
                Button("Try Again", action: installer.activate)
            default:
                EmptyView()
            }
            if accessDenied {
                Text("Camera access is off for WebCamDroid, so other apps get no picture. Turn it on in System Settings → Privacy & Security → Camera.")
                    .font(.caption).foregroundStyle(.orange)
            }
        }
    }

    private var title: String {
        switch installer.status {
        case .unknown: return "Not installed"
        case .installing: return "Installing…"
        case .needsApproval: return "Waiting for your approval"
        case .installed: return "“WebCamDroid” camera is ready"
        case .needsRestart: return "Restart your Mac to finish"
        case .notInApplications: return "Move the app to Applications"
        case .failed: return "Couldn’t install the camera"
        }
    }

    private var detail: String? {
        switch installer.status {
        case .installed: return "Choose “WebCamDroid” as the camera in FaceTime, Zoom, Meet, Teams or OBS."
        case .needsApproval: return "Allow WebCamDroid under General → Login Items & Extensions → Camera Extensions."
        case .notInApplications: return "macOS only installs camera extensions from apps in the Applications folder."
        case .failed(let message): return message
        default: return nil
        }
    }

    private var icon: String {
        switch installer.status {
        case .installed: return "checkmark.circle.fill"
        case .installing: return "hourglass"
        case .failed, .notInApplications, .needsRestart, .needsApproval: return "exclamationmark.triangle.fill"
        case .unknown: return "video.badge.plus"
        }
    }

    private var color: Color {
        switch installer.status {
        case .installed: return .green
        case .failed, .notInApplications, .needsApproval, .needsRestart: return .orange
        default: return .primary
        }
    }
}
