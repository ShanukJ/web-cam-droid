import Foundation
import SystemExtensions

/// Installs (activates) the Camera Extension that makes "WebCamDroid" appear as
/// a camera in other apps. macOS asks the user to allow it once in System Settings.
@MainActor
final class ExtensionInstaller: NSObject, ObservableObject {
    static let extensionID = "com.webcamdroid.WebCamDroid.CameraExtension"

    enum Status: Equatable {
        case unknown
        case installing
        case needsApproval
        case installed
        case needsRestart
        case notInApplications
        case failed(String)
    }

    @Published private(set) var status: Status = .unknown

    /// Asks macOS to install or update the extension. Safe to call on every launch.
    func activate() {
        guard Bundle.main.bundleURL.deletingLastPathComponent().path == "/Applications" else {
            status = .notInApplications
            return
        }
        status = .installing
        let request = OSSystemExtensionRequest.activationRequest(forExtensionWithIdentifier: Self.extensionID, queue: .main)
        request.delegate = self
        OSSystemExtensionManager.shared.submitRequest(request)
    }

    func deactivate() {
        let request = OSSystemExtensionRequest.deactivationRequest(forExtensionWithIdentifier: Self.extensionID, queue: .main)
        request.delegate = self
        OSSystemExtensionManager.shared.submitRequest(request)
    }

    private func set(_ s: Status) {
        status = s
    }
}

extension ExtensionInstaller: OSSystemExtensionRequestDelegate {
    nonisolated func request(_ request: OSSystemExtensionRequest,
                             actionForReplacingExtension existing: OSSystemExtensionProperties,
                             withExtension ext: OSSystemExtensionProperties) -> OSSystemExtensionRequest.ReplacementAction {
        .replace
    }

    nonisolated func requestNeedsUserApproval(_ request: OSSystemExtensionRequest) {
        MainActor.assumeIsolated { set(.needsApproval) }
    }

    nonisolated func request(_ request: OSSystemExtensionRequest, didFinishWithResult result: OSSystemExtensionRequest.Result) {
        MainActor.assumeIsolated {
            set(result == .completed ? .installed : .needsRestart)
        }
    }

    nonisolated func request(_ request: OSSystemExtensionRequest, didFailWithError error: Error) {
        MainActor.assumeIsolated {
            let e = error as NSError
            if e.domain == OSSystemExtensionErrorDomain && e.code == OSSystemExtensionError.unsupportedParentBundleLocation.rawValue {
                set(.notInApplications)
            } else {
                set(.failed(e.localizedDescription))
            }
        }
    }
}
