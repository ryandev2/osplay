import SwiftUI

@main
struct OsplayApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    private let dependencies: AppDependencies
    @State private var connection: ConnectionViewModel
    @State private var settings: SettingsViewModel
    @State private var updates: UpdatesViewModel
    private let onboarding: OnboardingWindow
    #if DEBUG
        @State private var developerDisplays: DeveloperDisplaysViewModel
        @State private var developerHostTest: DeveloperHostTestViewModel
        @State private var developerLoopback: DeveloperLoopbackViewModel
    #endif

    init() {
        let dependencies = AppDependencies()
        self.dependencies = dependencies
        let connection = ConnectionViewModel(dependencies: dependencies)
        _connection = State(initialValue: connection)
        let onboardingModel = OnboardingViewModel(
            permissions: dependencies.permissions, localNetworkCheck: BonjourLocalNetworkCheck(),
            settings: dependencies.settings, audioPermission: dependencies.audioPermission,
            offersSystemAudio: dependencies.audioCaptures.isAvailable)
        let onboarding = OnboardingWindow(viewModel: onboardingModel)
        self.onboarding = onboarding
        _settings = State(
            initialValue: SettingsViewModel(
                settings: dependencies.settings, connection: connection, launchAtLogin: SystemLaunchAtLogin(),
                hotkeys: dependencies.hotkeys, logs: UnifiedLogExporter(), showPermissions: onboarding.show))
        let updates = UpdatesViewModel(settings: dependencies.settings, checker: GitHubUpdateChecker())
        _updates = State(initialValue: updates)
        let firstLaunchMenu = FirstLaunchMenu(settings: dependencies.settings, openMenu: MenuWindow.open)
        onboarding.onClose = {
            firstLaunchMenu.onboardingClosed()
            if dependencies.settings.extendsAtLaunch && connection.hasScreenRecordingAccess && connection.mode == .off {
                connection.setMode(.sharing)
            }
        }
        AppDelegate.onLaunch = {
            let showsOnboarding = onboardingModel.needsAttention
            if showsOnboarding { onboarding.show() }
            if !showsOnboarding && dependencies.settings.extendsAtLaunch {
                connection.setMode(.sharing)
            }
            firstLaunchMenu.launched(showsOnboarding: showsOnboarding)
            Task { await updates.checkIfDue() }
        }
        AppDelegate.onTerminate = connection.saveWindowPlacementsBeforeQuit
        #if DEBUG
            _developerDisplays = State(initialValue: DeveloperDisplaysViewModel(provider: dependencies.virtualDisplays))
            _developerHostTest = State(
                initialValue: DeveloperHostTestViewModel(
                    provider: dependencies.virtualDisplays, captures: dependencies.captures,
                    encoders: dependencies.encoders, permissions: dependencies.permissions,
                    audioCaptures: dependencies.audioCaptures, audioPermission: dependencies.audioPermission))
            _developerLoopback = State(initialValue: DeveloperLoopbackViewModel(dependencies: dependencies))
        #endif
    }

    var body: some Scene {
        MenuBarExtra {
            #if DEBUG
                MenuView(
                    connection: connection, settings: dependencies.settings, updates: updates,
                    openOnboarding: onboarding.show, developer: DeveloperTools(view: AnyView(developerSections)))
            #else
                MenuView(
                    connection: connection, settings: dependencies.settings, updates: updates,
                    openOnboarding: onboarding.show)
            #endif
        } label: {
            Label("app.name", image: Theme.Artwork.menuBar)
        }
        .menuBarExtraStyle(.window)

        Settings {
            SettingsView(viewModel: settings, updates: updates)
        }
    }

    #if DEBUG
        private var developerSections: some View {
            VStack(alignment: .leading, spacing: Theme.Spacing.medium) {
                DeveloperDisplaysView(viewModel: developerDisplays)
                Divider()
                DeveloperHostTestView(viewModel: developerHostTest)
                Divider()
                DeveloperLoopbackView(viewModel: developerLoopback)
                Divider()
                SimulatedTVView(connection: connection)
            }
        }
    #endif
}

/// Opens the permissions window at launch when something is missing, and the menu when Osplay is
/// opened again while it runs (as the Windows shell opens its panel).
final class AppDelegate: NSObject, NSApplicationDelegate {
    @MainActor static var onLaunch: (() -> Void)?
    @MainActor static var onTerminate: (() -> Void)?

    @MainActor
    func applicationDidFinishLaunching(_ notification: Notification) {
        Self.onLaunch?()
    }

    @MainActor
    func applicationWillTerminate(_ notification: Notification) {
        Self.onTerminate?()
    }

    @MainActor
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        MenuWindow.open()
        return false
    }
}
