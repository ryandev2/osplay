import ApplicationServices
import CoreGraphics
import Foundation

/// TCC permissions the app depends on. Onboarding (Phase 11) builds on the same service.
protocol PermissionChecking: Sendable {
    /// Screen Recording, required by ScreenCaptureKit. Checking never prompts.
    var hasScreenRecordingAccess: Bool { get }
    /// Shows the system prompt once per app install; afterwards only System Settings can grant it.
    func requestScreenRecordingAccess() -> Bool
    /// The Screen Recording pane of System Settings.
    var screenRecordingSettingsURL: URL? { get }
    /// The Local Network pane of System Settings.
    var localNetworkSettingsURL: URL? { get }
    /// Accessibility is needed only for a Windows mouse controlling this Mac.
    var hasAccessibilityAccess: Bool { get }
    func requestAccessibilityAccess() -> Bool
    var accessibilitySettingsURL: URL? { get }
}

struct SystemPermissions: PermissionChecking {
    var hasScreenRecordingAccess: Bool { CGPreflightScreenCaptureAccess() }

    func requestScreenRecordingAccess() -> Bool { CGRequestScreenCaptureAccess() }

    var screenRecordingSettingsURL: URL? {
        URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture")
    }

    var localNetworkSettingsURL: URL? {
        URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_LocalNetwork")
    }

    var hasAccessibilityAccess: Bool { AXIsProcessTrusted() }

    func requestAccessibilityAccess() -> Bool {
        AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
    }

    var accessibilitySettingsURL: URL? {
        URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")
    }
}
