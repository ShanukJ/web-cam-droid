import CoreMediaIO
import Foundation

// The WebCamDroid Camera Extension: a virtual camera that video apps open like
// any webcam. The WebCamDroid app feeds it frames through the sink stream.
let providerSource = ExtensionProviderSource(clientQueue: nil)
CMIOExtensionProvider.startService(provider: providerSource.provider)
CFRunLoopRun()
