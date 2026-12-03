import AppKit
import ApplicationServices
import CryptoKit

struct WindowPlacement: Codable, Equatable {
    /// Nil for an app with one window. For multi-window apps this is an identifier or a title digest.
    let windowKey: String?
    let monitorID: UInt8
    /// Position and size as fractions of the display's usable area.
    let frame: CGRect

    static func relativeFrame(_ frame: CGRect, in area: CGRect) -> CGRect {
        CGRect(
            x: (frame.minX - area.minX) / area.width, y: (frame.minY - area.minY) / area.height,
            width: frame.width / area.width, height: frame.height / area.height)
    }

    func restoredFrame(in area: CGRect) -> CGRect {
        let width = min(area.width, max(1, frame.width * area.width))
        let height = min(area.height, max(1, frame.height * area.height))
        return CGRect(
            x: min(area.maxX - width, max(area.minX, area.minX + frame.minX * area.width)),
            y: min(area.maxY - height, max(area.minY, area.minY + frame.minY * area.height)),
            width: width, height: height)
    }

    func matchingWindow(in keys: [String?]) -> Int? {
        guard let windowKey else { return keys.count == 1 ? 0 : nil }
        let matches = keys.indices.filter { keys[$0] == windowKey }
        return matches.count == 1 ? matches.first : nil
    }
}

/// One layout per connected Windows PC. Records window geometry locally and restores each match once.
@MainActor
final class WindowsWindowPlacement {
    private struct Window {
        let element: AXUIElement
        let key: String?
        let frame: CGRect
    }

    private let settings: AppSettings
    private let permissions: any PermissionChecking
    private var deviceID: String?
    private var displays: [UInt8: CGDirectDisplayID] = [:]
    private var pending: [String: [WindowPlacement]] = [:]
    private var deadline: ContinuousClock.Instant?
    private var task: Task<Void, Never>?

    init(settings: AppSettings, permissions: any PermissionChecking) {
        self.settings = settings
        self.permissions = permissions
    }

    func start(deviceID: String, displays: [UInt8: CGDirectDisplayID]) {
        stop()
        self.deviceID = deviceID
        self.displays = displays
        pending = settings.windowPlacements(for: deviceID)
        deadline = .now + .seconds(15)
        task = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(750))
            while !Task.isCancelled {
                self?.update(restoring: true)
                try? await Task.sleep(for: .seconds(2))
            }
        }
    }

    func stop() {
        task?.cancel()
        task = nil
        update(restoring: false)
        deviceID = nil
        displays = [:]
        pending = [:]
        deadline = nil
    }

    func displayWillBeRemoved(_ id: CGDirectDisplayID) {
        update(restoring: false)
        displays = displays.filter { $0.value != id }
    }

    private func update(restoring: Bool) {
        guard let deviceID, permissions.hasAccessibilityAccess, !displays.isEmpty else { return }
        let areas = Dictionary(uniqueKeysWithValues: displays.compactMap { id, display in
            Self.workArea(for: display).map { (id, $0) }
        })
        // A disappearing display can already have sent its windows back to the Mac.
        guard areas.count == displays.count else { return }
        let targets = displays.mapValues(CGDisplayBounds)
        guard let entries = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                                     kCGNullWindowID) as? [[String: Any]]
        else { return }
        let remoteProcesses = Set(entries.compactMap { entry -> pid_t? in
            guard entry[kCGWindowLayer as String] as? Int == 0,
                let bounds = entry[kCGWindowBounds as String] as? [String: Any],
                let frame = CGRect(dictionaryRepresentation: bounds as CFDictionary),
                targets.values.contains(where: { $0.contains(CGPoint(x: frame.midX, y: frame.midY)) })
            else { return nil }
            return entry[kCGWindowOwnerPID as String] as? pid_t
        })

        var saved = settings.windowPlacements(for: deviceID)
        let restoreWindowIsOpen = deadline.map { ContinuousClock.now < $0 } == true
        for app in NSWorkspace.shared.runningApplications where app.activationPolicy == .regular {
            let pid = app.processIdentifier
            guard pid != ProcessInfo.processInfo.processIdentifier, let bundleID = app.bundleIdentifier,
                remoteProcesses.contains(pid) || saved[bundleID] != nil || pending[bundleID] != nil,
                let windows = Self.windows(for: pid), !windows.isEmpty
            else { continue }
            var restored = false
            if restoring, restoreWindowIsOpen, let placements = pending.removeValue(forKey: bundleID) {
                let keys = windows.map(\.key)
                var unmatched: [WindowPlacement] = []
                for placement in placements {
                    if let index = placement.matchingWindow(in: keys), let area = areas[placement.monitorID],
                        Self.move(windows[index], to: placement.restoredFrame(in: area))
                    {
                        restored = true
                    } else {
                        unmatched.append(placement)
                    }
                }
                pending[bundleID] = unmatched.isEmpty ? nil : unmatched
            }
            // Read back on the next pass so the window manager has time to move the window.
            if restored || (restoreWindowIsOpen && pending[bundleID] != nil) { continue }
            let keys = windows.map(\.key)
            let placements = windows.compactMap { window -> WindowPlacement? in
                let center = CGPoint(x: window.frame.midX, y: window.frame.midY)
                guard let target = targets.first(where: { $0.value.contains(center) }),
                    let area = areas[target.key]
                else { return nil }
                let key = windows.count == 1 ? nil : window.key
                let placement = WindowPlacement(
                    windowKey: key, monitorID: target.key, frame: WindowPlacement.relativeFrame(window.frame, in: area))
                return placement.matchingWindow(in: keys) == nil ? nil : placement
            }
            // Keep records for a temporarily disconnected monitor.
            let offline = saved[bundleID, default: []].filter { areas[$0.monitorID] == nil }
            let updated = placements + offline.filter { old in !placements.contains { $0.windowKey == old.windowKey } }
            saved[bundleID] = updated.isEmpty ? nil : updated
        }
        settings.setWindowPlacements(saved, for: deviceID)
    }

    private static func workArea(for display: CGDirectDisplayID) -> CGRect? {
        guard CGDisplayIsActive(display) != 0, let screen = NSScreen.screens.first(where: {
            ($0.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? NSNumber)?.uint32Value == display
        }) else { return nil }
        let visible = screen.visibleFrame
        guard visible.width > 0, visible.height > 0 else { return nil }
        let bounds = CGDisplayBounds(display)
        return CGRect(x: bounds.minX + visible.minX - screen.frame.minX,
                      y: bounds.minY + screen.frame.maxY - visible.maxY,
                      width: visible.width, height: visible.height)
    }

    private static func windows(for pid: pid_t) -> [Window]? {
        let application = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(application, 0.1)
        guard let windows = attribute(application, kAXWindowsAttribute) as? [AXUIElement] else { return nil }
        return windows.compactMap { window in
            guard attribute(window, kAXSubroleAttribute) as? String == kAXStandardWindowSubrole,
                attribute(window, kAXMinimizedAttribute) as? Bool != true,
                attribute(window, "AXFullScreen") as? Bool != true,
                let frame = frame(of: window)
            else { return nil }
            let identifier = attribute(window, kAXIdentifierAttribute) as? String
            let title = attribute(window, kAXTitleAttribute) as? String
            let key = identifier.flatMap { $0.isEmpty ? nil : "id:" + digest($0) }
                ?? title.flatMap { $0.isEmpty ? nil : "title:" + digest($0) }
            return Window(element: window, key: key, frame: frame)
        }
    }

    private static func digest(_ text: String) -> String {
        SHA256.hash(data: Data(text.utf8)).description
    }

    private static func attribute(_ window: AXUIElement, _ attribute: String) -> CFTypeRef? {
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(window, attribute as CFString, &value) == .success ? value : nil
    }

    private static func frame(of window: AXUIElement) -> CGRect? {
        var point = CGPoint.zero
        var size = CGSize.zero
        guard let rawPosition = attribute(window, kAXPositionAttribute), CFGetTypeID(rawPosition) == AXValueGetTypeID(),
            let rawSize = attribute(window, kAXSizeAttribute), CFGetTypeID(rawSize) == AXValueGetTypeID(),
            AXValueGetValue(rawPosition as! AXValue, .cgPoint, &point),
            AXValueGetValue(rawSize as! AXValue, .cgSize, &size), size.width > 0, size.height > 0
        else { return nil }
        return CGRect(origin: point, size: size)
    }

    private static func move(_ window: Window, to frame: CGRect) -> Bool {
        var position = frame.origin
        guard let positionValue = AXValueCreate(.cgPoint, &position) else { return false }
        let moved =
            AXUIElementSetAttributeValue(window.element, kAXPositionAttribute as CFString, positionValue) == .success
        guard moved else { return false }
        var size = frame.size
        if let value = AXValueCreate(.cgSize, &size), window.frame.size != frame.size {
            AXUIElementSetAttributeValue(window.element, kAXSizeAttribute as CFString, value)
            AXUIElementSetAttributeValue(window.element, kAXPositionAttribute as CFString,
                                        positionValue)
        }
        return true
    }
}
