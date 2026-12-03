import AppKit
import CoreBridge
import SwiftUI

/// The menu bar window (DEVPLAN Phase 11): role, nearby computers, the current session, quality,
/// and the way to Settings.
struct MenuView: View {
    let connection: ConnectionViewModel
    @Bindable var settings: AppSettings
    let updates: UpdatesViewModel
    let openOnboarding: () -> Void
    #if DEBUG
        let developer: DeveloperTools
    #endif

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Spacing.large) {
            MenuHeader(status: connection.status)
            if let update = updates.available {
                UpdateBanner(version: update.version, download: updates.openDownload)
            }
            if needsPermissions {
                PermissionsBanner(open: openOnboarding)
            }
            if let warning = connection.networkWarning {
                NetworkUseWarning(
                    cost: warning, confirm: connection.confirmNetworkUse,
                    cancel: { connection.setMode(.off) })
            } else {
                RoleCards(connection: connection)
            }

            if let request = connection.mouseControlRequest {
                VStack(alignment: .leading, spacing: Theme.Spacing.small) {
                    Text("menu.mouse.request \(request.name)")
                        .font(Theme.Typography.rowTitle)
                    if connection.mouseNeedsAccessibility {
                        Text("menu.mouse.accessibility")
                            .foregroundStyle(Theme.Colors.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    HStack {
                        Button("menu.mouse.deny") { connection.answerMouseControl(false) }
                        if !connection.mouseRequestSupportsBuiltInDisplay {
                            Button("menu.mouse.allow") { connection.answerMouseControl(true) }
                                .buttonStyle(.borderedProminent)
                        }
                    }
                    if connection.mouseRequestSupportsBuiltInDisplay {
                        Button("menu.mouse.allowShared") { connection.answerMouseControl(true) }
                        Button("menu.mouse.allowBuiltIn") {
                            connection.answerMouseControl(true, allowsBuiltInDisplay: true)
                        }
                        .buttonStyle(.borderedProminent)
                    }
                }
            } else if let controller = connection.mouseControlViewer {
                LabeledContent("menu.mouse.active \(controller.name)") {
                    Button("menu.mouse.stop", action: connection.stopWindowsMouse)
                }
            }

            switch connection.mode {
            case .off:
                EmptyView()
            case .sharing:
                SharingSection(
                    connection: connection, quality: $settings.qualityPreset, streamSize: $settings.streamSize,
                    swapHotkey: settings.swapHotkey)
            case .viewing:
                ViewingSection(connection: connection, hotkey: settings.viewerHotkey, swapHotkey: settings.swapHotkey)
            }

            if let error = connection.error {
                ErrorBanner(error: error, connection: connection)
            }

            #if DEBUG
                Divider()
                DisclosureGroup("developer.tools") {
                    developer.view
                }
                .font(Theme.Typography.caption)
            #endif
        }
        .padding(Theme.Spacing.large)
        .frame(width: Theme.Size.menuWidth, alignment: .leading)
        .background(MenuWindowReader())
    }

    private var needsPermissions: Bool {
        !connection.hasScreenRecordingAccess || connection.error?.needsLocalNetworkPermission == true
    }
}

#if DEBUG
    /// The debug-only developer sections, built by the app.
    struct DeveloperTools {
        let view: AnyView
    }
#endif

private struct MenuHeader: View {
    let status: ConnectionViewModel.Status
    @Environment(\.openSettings) private var openSettings

    var body: some View {
        HStack(alignment: .top, spacing: Theme.Spacing.medium) {
            VStack(alignment: .leading, spacing: Theme.Spacing.small) {
                Text("app.name")
                    .font(Theme.Typography.title)
                Text(statusText)
                    .font(Theme.Typography.caption)
                    .foregroundStyle(Theme.Colors.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .accessibilityElement(children: .combine)
            Spacer()
            // A plain button: SettingsLink swallows the click, so nothing could front its window.
            Button {
                openSettings()
                SettingsWindow.bringToFront()
            } label: {
                Label("menu.settings", systemImage: Theme.Symbol.settings)
            }
            Button {
                NSApplication.shared.terminate(nil)
            } label: {
                Label("menu.quit", systemImage: Theme.Symbol.quit)
            }
            .keyboardShortcut("q")
        }
        .labelStyle(.iconOnly)
        .font(Theme.Typography.symbol)
        .buttonStyle(.borderless)
    }

    private var statusText: LocalizedStringKey {
        switch status {
        case .idle: "menu.status.idle"
        case .waitingForViewer: "connection.status.waiting"
        case .connecting(let peer): "connection.status.connecting \(peer)"
        case .connected(let peer): "connection.status.connected \(peer)"
        case .connectedMany(let count): "connection.status.connectedMany \(count)"
        case .swapping(let peer): "connection.status.swapping \(peer)"
        case .reconnecting(let peer): "connection.status.reconnecting \(peer)"
        }
    }
}

private struct NetworkUseWarning: View {
    let cost: NetworkUseGate.Cost
    let confirm: () -> Void
    let cancel: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Spacing.medium) {
            Label(
                cost == .hotspot ? "menu.network.hotspot" : "menu.network.lowDataMode",
                systemImage: "exclamationmark.triangle"
            )
            .font(Theme.Typography.rowTitle)
            Text("menu.network.question")
                .foregroundStyle(Theme.Colors.secondary)
                .fixedSize(horizontal: false, vertical: true)
            HStack {
                Spacer()
                Button("menu.network.cancel", action: cancel)
                    .keyboardShortcut(.cancelAction)
                Button("menu.network.continue", action: confirm)
                    .buttonStyle(.borderedProminent)
            }
        }
        .accessibilityElement(children: .contain)
    }
}

/// The two roles as cards; selecting the active one again turns Osplay off.
private struct RoleCards: View {
    let connection: ConnectionViewModel

    var body: some View {
        VStack(spacing: Theme.Spacing.medium) {
            RoleCard(
                symbol: Theme.Symbol.sharing, title: "connection.mode.sharing", detail: "menu.role.sharing.detail",
                selected: connection.mode == .sharing
            ) { toggle(.sharing) }
            RoleCard(
                symbol: Theme.Symbol.viewing, title: "connection.mode.viewing", detail: "menu.role.viewing.detail",
                selected: connection.mode == .viewing
            ) { toggle(.viewing) }
        }
    }

    private func toggle(_ mode: ConnectionViewModel.Mode) {
        connection.setMode(connection.mode == mode ? .off : mode)
    }
}

private struct RoleCard: View {
    let symbol: String
    let title: LocalizedStringKey
    let detail: LocalizedStringKey
    let selected: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            HStack(alignment: .top, spacing: Theme.Spacing.medium) {
                Image(systemName: symbol)
                    .font(Theme.Typography.symbol)
                    .foregroundStyle(selected ? Theme.Colors.onAccent : Theme.Colors.accent)
                    .frame(width: Theme.Size.symbolColumn)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: Theme.Spacing.small) {
                    Text(title)
                        .font(Theme.Typography.rowTitle)
                    Text(detail)
                        .font(Theme.Typography.caption)
                        .foregroundStyle(selected ? Theme.Colors.onAccent : Theme.Colors.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                        .multilineTextAlignment(.leading)
                }
                Spacer(minLength: 0)
            }
            .foregroundStyle(selected ? Theme.Colors.onAccent : Theme.Colors.primary)
            .padding(Theme.Spacing.medium)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(
                selected ? Theme.Colors.accent : Theme.Colors.card,
                in: RoundedRectangle(cornerRadius: Theme.Radius.card)
            )
            .contentShape(RoundedRectangle(cornerRadius: Theme.Radius.card))
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(selected ? .isSelected : [])
        .accessibilityHint(Text(selected ? "menu.role.hint.selected" : "menu.role.hint"))
    }
}

/// A newer release exists: its version and the way to its download page.
private struct UpdateBanner: View {
    let version: ReleaseVersion
    let download: () -> Void

    var body: some View {
        Card {
            HStack(alignment: .top, spacing: Theme.Spacing.medium) {
                Image(systemName: Theme.Symbol.update)
                    .font(Theme.Typography.symbol)
                    .foregroundStyle(Theme.Colors.accent)
                    .frame(width: Theme.Size.symbolColumn)
                    .accessibilityHidden(true)
                Text("updates.available \(version.description)")
                    .font(Theme.Typography.rowTitle)
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 0)
                Button("updates.download", action: download)
            }
        }
    }
}

private struct PermissionsBanner: View {
    let open: () -> Void

    var body: some View {
        Button(action: open) {
            HStack(alignment: .top, spacing: Theme.Spacing.medium) {
                Image(systemName: Theme.Symbol.warning)
                    .foregroundStyle(Theme.Colors.warning)
                    .accessibilityHidden(true)
                Text("menu.permissionsMissing")
                    .font(Theme.Typography.caption)
                    .fixedSize(horizontal: false, vertical: true)
                    .multilineTextAlignment(.leading)
                Spacer(minLength: 0)
            }
        }
        .buttonStyle(.plain)
    }
}

private struct SharingSection: View {
    let connection: ConnectionViewModel
    @Binding var quality: QualityPreset
    @Binding var streamSize: StreamSizePreset
    let swapHotkey: Hotkey

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Spacing.medium) {
            ForEach(connection.viewers) { viewer in
                ViewerRow(
                    viewer: viewer, canSendSound: connection.canSendSound,
                    setSound: { connection.setSound(viewer, $0) }, disconnect: { connection.disconnect(viewer) })
            }
            WaitingRow(isFirst: connection.viewers.isEmpty, hasDisplaysLeft: connection.hasDisplaysLeft)
            if connection.canSwapRoles {
                SwapRow(connection: connection, hotkey: swapHotkey)
            }
            Picker("menu.quality", selection: $quality) {
                ForEach(QualityPreset.allCases) { preset in
                    Text(preset.title).tag(preset)
                }
            }
            .pickerStyle(.menu)
            Picker("menu.streamSize", selection: $streamSize) {
                ForEach(StreamSizePreset.allCases) { preset in
                    Text(preset.title).tag(preset)
                }
            }
            .pickerStyle(.menu)
            Text("menu.quality.hint")
                .font(Theme.Typography.caption)
                .foregroundStyle(Theme.Colors.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

/// A computer this Mac extends onto, with its own Disconnect (DECISIONS.md, 2026-10-25) and, when
/// it plays sound, the choice to play this Mac's sound there (AUD-02).
private struct ViewerRow: View {
    let viewer: ConnectionViewModel.ConnectedViewer
    let canSendSound: Bool
    let setSound: (Bool) -> Void
    let disconnect: () -> Void

    var body: some View {
        Card {
            HStack(alignment: .top, spacing: Theme.Spacing.medium) {
                Image(systemName: Theme.Symbol.device(viewer.platform))
                    .font(Theme.Typography.symbol)
                    .foregroundStyle(Theme.Colors.accent)
                    .frame(width: Theme.Size.symbolColumn)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: Theme.Spacing.small) {
                    Text(verbatim: viewer.name)
                        .font(Theme.Typography.rowTitle)
                        .fixedSize(horizontal: false, vertical: true)
                    Text(
                        viewer.displayCount == 0
                            ? "menu.sharing.connecting" : "menu.sharing.displays \(viewer.displayCount)"
                    )
                    .font(Theme.Typography.caption)
                    .foregroundStyle(Theme.Colors.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    if viewer.soundOn {
                        Text("menu.sound.playing")
                            .font(Theme.Typography.caption)
                            .foregroundStyle(Theme.Colors.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    } else if viewer.playsAudio && !canSendSound {
                        Text("menu.sound.needsNewerMacOS")
                            .font(Theme.Typography.caption)
                            .foregroundStyle(Theme.Colors.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                Spacer(minLength: 0)
                if viewer.playsAudio && canSendSound && viewer.displayCount > 0 {
                    Button {
                        setSound(!viewer.soundOn)
                    } label: {
                        Label(
                            viewer.soundOn ? "menu.sound.backToMac" : "menu.sound.toDisplay",
                            systemImage: viewer.soundOn ? Theme.Symbol.soundOnDisplay : Theme.Symbol.soundOnMac)
                    }
                    .labelStyle(.iconOnly)
                    .font(Theme.Typography.symbol)
                    .foregroundStyle(viewer.soundOn ? Theme.Colors.accent : Theme.Colors.secondary)
                    .buttonStyle(.borderless)
                    .help(Text(viewer.soundOn ? "menu.sound.backToMac" : "menu.sound.toDisplay"))
                }
                Button(action: disconnect) {
                    Label("connection.disconnect", systemImage: Theme.Symbol.disconnect)
                }
                .labelStyle(.iconOnly)
                .font(Theme.Typography.symbol)
                .buttonStyle(.borderless)
                .help(Text("connection.disconnect"))
            }
        }
        .accessibilityElement(children: .contain)
    }
}

/// The host keeps listening: the next computer can connect while others stream.
private struct WaitingRow: View {
    let isFirst: Bool
    let hasDisplaysLeft: Bool

    var body: some View {
        Card {
            HStack(alignment: .top, spacing: Theme.Spacing.medium) {
                Image(systemName: Theme.Symbol.sharing)
                    .font(Theme.Typography.symbol)
                    .foregroundStyle(Theme.Colors.secondary)
                    .frame(width: Theme.Size.symbolColumn)
                    .accessibilityHidden(true)
                Text(text)
                    .font(isFirst ? Theme.Typography.rowTitle : Theme.Typography.caption)
                    .foregroundStyle(isFirst ? Theme.Colors.primary : Theme.Colors.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 0)
            }
        }
    }

    private var text: LocalizedStringKey {
        if !hasDisplaysLeft { return "menu.sharing.full" }
        return isFirst ? "menu.sharing.waiting" : "menu.sharing.waitingNext"
    }
}

private struct ViewingSection: View {
    let connection: ConnectionViewModel
    let hotkey: Hotkey
    let swapHotkey: Hotkey

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Spacing.medium) {
            DisplayPicker(connection: connection)
            Text("menu.nearby")
                .font(Theme.Typography.sectionTitle)
                .foregroundStyle(Theme.Colors.secondary)
            if connection.devices.isEmpty {
                Text("connection.searching")
                    .font(Theme.Typography.caption)
                    .foregroundStyle(Theme.Colors.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            ForEach(connection.devices) { device in
                DeviceRow(
                    name: connection.displayName(of: device), platform: device.advertisement.platform,
                    isPaired: connection.isPaired(device), isBusy: connection.isSessionActive
                ) {
                    connection.connect(to: device)
                    MenuWindow.close()  // the session continues; the menu is in the way of the new display
                }
            }
            if connection.isSessionActive {
                HStack {
                    Text("menu.hotkeyHint \(hotkey.displayText)")
                        .font(Theme.Typography.caption)
                        .foregroundStyle(Theme.Colors.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                    Spacer()
                    Button("connection.disconnect") { connection.disconnect() }
                }
                if connection.receivesSound {
                    ViewerSoundRow(connection: connection)
                }
                SwapRow(connection: connection, hotkey: swapHotkey)
            }
        }
    }
}

/// This Mac's displays where they sit; the selected ones are offered to hosts.
private struct DisplayPicker: View {
    let connection: ConnectionViewModel

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Spacing.medium) {
            Text("menu.displays")
                .font(Theme.Typography.sectionTitle)
                .foregroundStyle(Theme.Colors.secondary)
            DisplayPickerLayout(displays: connection.displays) { display in
                DisplayTile(display: display, isOffered: connection.isOffered(display)) {
                    connection.setOffered(display, !connection.isOffered(display))
                }
            }
            .disabled(connection.isSessionActive)
            Text("menu.displays.hint")
                .font(Theme.Typography.caption)
                .foregroundStyle(Theme.Colors.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}

/// Places one tile per display as the displays are arranged.
private struct DisplayPickerLayout<Tile: View>: View {
    let displays: [LocalDisplay]
    @ViewBuilder let tile: (LocalDisplay) -> Tile

    var body: some View {
        GeometryReader { geometry in
            let frames = DisplayPickerGeometry.tileFrames(
                of: displays, in: geometry.size, gap: Theme.DisplayPicker.gap)
            ZStack(alignment: .topLeading) {
                ForEach(displays) { display in
                    if let frame = frames[display.id] {
                        tile(display)
                            .frame(width: frame.width, height: frame.height)
                            .offset(x: frame.minX, y: frame.minY)
                    }
                }
            }
            .frame(width: geometry.size.width, height: geometry.size.height, alignment: .topLeading)
        }
        .frame(height: Theme.DisplayPicker.height)
    }
}

/// Where the picker draws each display: the arrangement scaled to fit and centered, with a gap
/// between neighbours.
enum DisplayPickerGeometry {
    static func tileFrames(of displays: [LocalDisplay], in size: CGSize, gap: CGFloat) -> [UInt8: CGRect] {
        let bounds = displays.map(\.frame).reduce(CGRect.null) { $0.union($1) }
        guard !bounds.isEmpty else { return [:] }
        let scale = min(size.width / bounds.width, size.height / bounds.height)
        let origin = CGPoint(
            x: (size.width - bounds.width * scale) / 2, y: (size.height - bounds.height * scale) / 2)
        return Dictionary(
            uniqueKeysWithValues: displays.map { display in
                let frame = CGRect(
                    x: origin.x + (display.frame.minX - bounds.minX) * scale,
                    y: origin.y + (display.frame.minY - bounds.minY) * scale,
                    width: display.frame.width * scale, height: display.frame.height * scale)
                // A tile too small for the gap keeps its full size rather than vanishing.
                let fits = frame.width > gap && frame.height > gap
                return (display.id, fits ? frame.insetBy(dx: gap / 2, dy: gap / 2) : frame)
            })
    }
}

private struct DisplayTile: View {
    let display: LocalDisplay
    let isOffered: Bool
    let toggle: () -> Void
    @State private var isHovered = false

    var body: some View {
        Button(action: toggle) {
            name
                .font(Theme.Typography.caption)
                .multilineTextAlignment(.center)
                .minimumScaleFactor(Theme.DisplayPicker.minimumTextScale)
                .foregroundStyle(isOffered ? Theme.Colors.primary : Theme.Colors.secondary)
                .padding(Theme.Spacing.small)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(
                    isHovered ? Theme.DisplayPicker.hoverFill : Theme.DisplayPicker.fill,
                    in: RoundedRectangle(cornerRadius: Theme.DisplayPicker.cornerRadius)
                )
                .overlay(
                    RoundedRectangle(cornerRadius: Theme.DisplayPicker.cornerRadius)
                        .strokeBorder(
                            isOffered ? Theme.DisplayPicker.selectedBorder : Theme.DisplayPicker.border,
                            lineWidth: Theme.DisplayPicker.borderWidth)
                )
                .contentShape(RoundedRectangle(cornerRadius: Theme.DisplayPicker.cornerRadius))
        }
        .buttonStyle(.plain)
        .onHover { isHovered = $0 }
        .help(Text("menu.displays.size \(display.description.widthPixels) \(display.description.heightPixels)"))
        .accessibilityLabel(name)
        .accessibilityValue(Text(isOffered ? "menu.displays.offered" : "menu.displays.leftOut"))
        .accessibilityAddTraits(isOffered ? .isSelected : [])
    }

    private var name: Text {
        display.description.name.isEmpty
            ? Text("menu.displays.fallback \(Int(display.id) + 1)") : Text(verbatim: display.description.name)
    }
}

/// Reverses the roles of the running session, by button or by the swap hotkey.
/// While viewing: the other computer's sound plays on this Mac; the button mutes it here at once.
private struct ViewerSoundRow: View {
    let connection: ConnectionViewModel

    var body: some View {
        let muted = connection.soundMuted
        HStack(alignment: .top) {
            Text(muted ? "menu.viewerSound.muted" : "menu.viewerSound.playing")
                .font(Theme.Typography.caption)
                .foregroundStyle(Theme.Colors.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer()
            Button {
                connection.setSoundMuted(!muted)
            } label: {
                Label(
                    muted ? "menu.viewerSound.unmute" : "menu.viewerSound.mute",
                    systemImage: muted ? Theme.Symbol.viewerSoundMuted : Theme.Symbol.viewerSoundOn)
            }
            .labelStyle(.iconOnly)
            .font(Theme.Typography.symbol)
            .foregroundStyle(muted ? Theme.Colors.secondary : Theme.Colors.accent)
            .buttonStyle(.borderless)
            .help(Text(muted ? "menu.viewerSound.unmute" : "menu.viewerSound.mute"))
        }
    }
}

private struct SwapRow: View {
    let connection: ConnectionViewModel
    let hotkey: Hotkey

    var body: some View {
        HStack(alignment: .top) {
            Text(
                connection.swapHotkeyUnavailable
                    ? "menu.swap.hotkeyTaken \(hotkey.displayText)" : "menu.swap.hint \(hotkey.displayText)"
            )
            .font(Theme.Typography.caption)
            .foregroundStyle(Theme.Colors.secondary)
            .fixedSize(horizontal: false, vertical: true)
            Spacer()
            Button("menu.swap") { connection.swapRoles() }
        }
    }
}

private struct DeviceRow: View {
    let name: String
    let platform: PeerPlatform
    let isPaired: Bool
    let isBusy: Bool
    let connect: () -> Void

    var body: some View {
        Card {
            HStack(spacing: Theme.Spacing.medium) {
                Image(systemName: Theme.Symbol.device(platform))
                    .font(Theme.Typography.symbol)
                    .frame(width: Theme.Size.symbolColumn)
                    .accessibilityHidden(true)
                VStack(alignment: .leading) {
                    Text(verbatim: name)
                        .font(Theme.Typography.rowTitle)
                        .fixedSize(horizontal: false, vertical: true)
                    Text(isPaired ? "menu.device.paired" : "menu.device.new")
                        .font(Theme.Typography.caption)
                        .foregroundStyle(Theme.Colors.secondary)
                }
                Spacer()
                Button("connection.connect", action: connect)
                    .disabled(isBusy)
            }
        }
        .accessibilityElement(children: .combine)
    }
}

private struct ErrorBanner: View {
    let error: ConnectionError
    let connection: ConnectionViewModel

    var body: some View {
        HStack(alignment: .top, spacing: Theme.Spacing.medium) {
            Image(systemName: Theme.Symbol.warning)
                .foregroundStyle(Theme.Colors.warning)
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: Theme.Spacing.small) {
                Text(error.message)
                    .font(Theme.Typography.caption)
                    .fixedSize(horizontal: false, vertical: true)
                if error.needsScreenRecordingPermission {
                    Button("permission.screenRecording.open") { connection.openScreenRecordingSettings() }
                }
                if error.needsLocalNetworkPermission {
                    Button("permission.localNetwork.open") { connection.openLocalNetworkSettings() }
                }
            }
        }
        .accessibilityElement(children: .combine)
    }
}

/// A grouped module, like Control Center's.
struct Card<Content: View>: View {
    @ViewBuilder let content: Content

    var body: some View {
        content
            .padding(Theme.Spacing.medium)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Theme.Colors.card, in: RoundedRectangle(cornerRadius: Theme.Radius.card))
    }
}

extension StreamSizePreset {
    var title: LocalizedStringKey {
        switch self {
        case .hd720: "streamSize.hd720"
        case .hd1080: "streamSize.hd1080"
        case .qhd1440: "streamSize.qhd1440"
        case .native: "streamSize.native"
        }
    }
}

extension QualityPreset {
    var title: LocalizedStringKey {
        switch self {
        case .balanced: "quality.balanced"
        case .high: "quality.high"
        case .ultra: "quality.ultra"
        }
    }
}
