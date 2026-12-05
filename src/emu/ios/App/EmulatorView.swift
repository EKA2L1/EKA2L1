import SwiftUI
import UIKit

// Fullscreen emulator screen: the render view fills the whole display (no
// navigation bar / status bar) and the virtual keypad floats above it — the
// keypad never resizes the game picture. Frontend actions that used to live in
// the navigation bar are reachable through the keypad's system menu key.
struct EmulatorView: View {
    let uid: UInt32

    @AppStorage(KeypadDefaults.fullscreenKey) private var fullscreenDisplay = false
    @AppStorage(KeypadDefaults.touchFullscreenKey) private var touchFullscreenDisplay = true
    @AppStorage(KeypadDefaults.orientationLockKey) private var lockGameOrientation = false
    @AppStorage(KeypadDefaults.portraitLayoutKey) private var portraitKeypadLayout = ""
    @AppStorage(KeypadDefaults.landscapeLayoutKey) private var landscapeKeypadLayout = ""
    @AppStorage private var dpadMode: DirectionPadMode
    @AppStorage(KeypadDefaults.opacityKey) private var keypadOpacity = KeypadDefaults.opacity
    @AppStorage(KeypadDefaults.hapticsEnabledKey) private var keypadHapticsEnabled = true
    @AppStorage(DisplayLayoutDefaults.portraitKey) private var portraitDisplayLayout = ""
    @AppStorage(DisplayLayoutDefaults.landscapeKey) private var landscapeDisplayLayout = ""
    @AppStorage("ios.showFPSOverlay") private var showFPSOverlay = false
    @AppStorage("ios.fpsOverlayX") private var fpsOverlayX = -1.0
    @AppStorage("ios.fpsOverlayY") private var fpsOverlayY = -1.0
    @Environment(\.dismiss) private var dismiss
    @State private var guestFatalDetails: String?
    @State private var sessionMessage: String?
    @State private var toastMessage: String?
    @State private var saveStates: [EKA2L1SaveState] = []
    @State private var showsSaveStates = false
    @State private var stateOperationRunning = false
    @State private var fpsDragStart: CGPoint?
    @State private var wasIdleTimerDisabled = false
    @State private var hostProxy = EmulatorHostProxy()
    // Per-game guest frame-rate cap (0 = unlimited); loaded on appear and
    // written straight through to the emulator when changed from Game Settings.
    @State private var frameLimit = 0
    // Real Window Server modes are queried once app launch has completed, so
    // the menu reflects the active device and later picks.
    @State private var guestScreenModes: [Int] = []
    @State private var guestScreenMode = -1
    // Whether the booted ROM is touch-driven (S60v5 / Symbian^3+); those use a
    // separate layout preference that defaults to the fullscreen layout.
    @State private var isTouchDevice = false
    @State private var screenSize: CGSize = .zero
    @State private var screenSafeAreaInsets = EdgeInsets()
    @State private var isEditingKeypad = false
    @State private var isEditingDisplay = false
    @State private var editingLandscape = false
    @State private var editingKeypadLayout: KeypadLayoutConfiguration?
    @State private var editingDisplayLayout: DisplayLayoutConfiguration?
    @State private var layoutResetImpacts = 0
    @State private var launchFullscreenOverride: Bool?
    // The -LaunchKeypadLayout testing argument seeds the layout only for the
    // first emulator screen of the process; later screens use stored settings.
    @MainActor private static var launchLayoutApplied = false

    init(uid: UInt32) {
        self.uid = uid
        _dpadMode = AppStorage(wrappedValue: .cross, "ios.keypadDPadMode.\(uid)")
    }

    // Either editor takes over the whole screen: guest touch input and the FPS
    // readout step aside for it.
    private var isEditingLayout: Bool {
        isEditingKeypad || isEditingDisplay
    }

    private var isFullscreen: Bool {
        if UserDefaults.standard.bool(forKey: "EKA2L1RegressionMode") {
            return false
        }
        return launchFullscreenOverride
            ?? (isTouchDevice ? touchFullscreenDisplay : fullscreenDisplay)
    }

    private var fullscreenSelection: Binding<Bool> {
        Binding(
            get: { isFullscreen },
            set: { value in
                launchFullscreenOverride = nil
                if isTouchDevice {
                    touchFullscreenDisplay = value
                } else {
                    fullscreenDisplay = value
                }
            }
        )
    }

    private var orientationLockSelection: Binding<Bool> {
        Binding(
            get: { lockGameOrientation },
            set: { value in
                lockGameOrientation = value
                DisplayOrientation.apply(isLocked: value)
            }
        )
    }

    // Writing the frame-limit binding pushes the new cap straight to the
    // emulator (which applies it live and persists it per app UID).
    private var frameLimitSelection: Binding<Int> {
        Binding(
            get: { frameLimit },
            set: { newValue in
                frameLimit = newValue
                EKA2L1Bridge.shared.setGuestFrameLimit(appUID: uid, limit: newValue)
            }
        )
    }

    private var guestScreenModeSelection: Binding<Int> {
        Binding(
            get: { guestScreenMode },
            set: { newValue in
                guestScreenMode = newValue
                EKA2L1Bridge.shared.setGuestScreenMode(appUID: uid, mode: newValue) { selectedMode in
                    Task { @MainActor in
                        if selectedMode >= 0 {
                            guestScreenMode = selectedMode
                        }
                    }
                }
            }
        )
    }

    private var menuActions: KeypadMenuActions {
        KeypadMenuActions(
            fullScreen: fullscreenSelection,
            locksOrientation: orientationLockSelection,
            editKeypadLayout: { beginEditingKeypadLayout() },
            editDisplayLayout: { beginEditingDisplayLayout() },
            guestScreenModes: guestScreenModes,
            guestScreenMode: guestScreenModeSelection,
            frameLimit: frameLimitSelection,
            saveState: { saveState() },
            showSaveStates: { showSaveStates() },
            saveScreenshot: { saveScreenshot() },
            exitGame: {
                EKA2L1Bridge.shared.closeRunningApp()
                dismiss()
            }
        )
    }

    var body: some View {
        GeometryReader { proxy in
            let controlSize = CGSize(
                width: proxy.size.width + proxy.safeAreaInsets.leading + proxy.safeAreaInsets.trailing,
                height: proxy.size.height + proxy.safeAreaInsets.top + proxy.safeAreaInsets.bottom
            )
            let keypadConfiguration = keypadConfiguration(
                in: proxy.size,
                safeAreaInsets: proxy.safeAreaInsets
            )
            ZStack(alignment: .topLeading) {
                EmulatorControllerView(
                    uid: uid,
                    host: hostProxy,
                    fullscreenLayout: isFullscreen,
                    displayLayout: displayConfiguration(in: proxy.size),
                    keypadHitRegions: (isEditingLayout || showsSaveStates)
                        ? [CGRect(origin: .zero, size: proxy.size)]
                        : keypadConfiguration.hitRegions(
                            in: proxy.size,
                            controlSize: controlSize,
                            fullScreen: isFullscreen
                        ),
                    onAppLaunch: { success in
                        guard success else { return }
                        refreshGuestScreenModes()
                    },
                    onAppExit: { fatalDetails in
                        if let fatalDetails {
                            guestFatalDetails = fatalDetails
                        } else {
                            dismiss()
                        }
                    }
                )
                .ignoresSafeArea()

                if showFPSOverlay && !isEditingLayout {
                    FPSOverlay()
                        .position(
                            x: overlayPosition(in: proxy.size).x,
                            y: overlayPosition(in: proxy.size).y
                        )
                        .gesture(
                            DragGesture()
                                .onChanged { value in
                                    let start = fpsDragStart ?? overlayPosition(in: proxy.size)
                                    fpsDragStart = start
                                    let point = clampedOverlayPosition(
                                        CGPoint(
                                            x: start.x + value.translation.width,
                                            y: start.y + value.translation.height
                                        ),
                                        in: proxy.size
                                    )
                                    fpsOverlayX = point.x
                                    fpsOverlayY = point.y
                                }
                                .onEnded { _ in
                                    fpsDragStart = nil
                                }
                        )
                        .onAppear {
                            ensureOverlayPosition(in: proxy.size)
                        }
                        .onChange(of: proxy.size) { newSize in
                            ensureOverlayPosition(in: newSize)
                        }
                        .accessibilityLabel(Text("emulator.fps.accessibility"))
                }
            }
            .overlay {
                keypadOverlay(
                    in: proxy.size,
                    safeAreaInsets: proxy.safeAreaInsets,
                    controlSize: controlSize,
                    configuration: keypadConfiguration
                )
            }
            .overlay {
                if showsSaveStates {
                    SaveStateList(
                        states: saveStates,
                        onLoad: { loadState($0.identifier) },
                        onClose: { showsSaveStates = false }
                    )
                }
            }
            .onAppear {
                screenSize = proxy.size
                screenSafeAreaInsets = proxy.safeAreaInsets
            }
            .onChange(of: proxy.size) {
                screenSize = $0
                screenSafeAreaInsets = proxy.safeAreaInsets
                constrainKeypadLayoutToWindow(
                    in: $0,
                    safeAreaInsets: proxy.safeAreaInsets
                )
            }
            .onChange(of: proxy.safeAreaInsets) {
                screenSafeAreaInsets = $0
                constrainKeypadLayoutToWindow(
                    in: proxy.size,
                    safeAreaInsets: $0
                )
            }
        }
        .background(Color.black.ignoresSafeArea())
        .statusBarHidden(true)
        .navigationBarBackButtonHidden(true)
        .toolbar(.hidden, for: .navigationBar)
        .persistentSystemOverlays(.hidden)
        .onAppear {
            wasIdleTimerDisabled = UIApplication.shared.isIdleTimerDisabled
            UIApplication.shared.isIdleTimerDisabled = true
            isTouchDevice = EKA2L1Bridge.shared.currentDeviceIsTouchScreen()
            frameLimit = EKA2L1Bridge.shared.guestFrameLimit(appUID: uid)
            if !Self.launchLayoutApplied,
               let forced = KeypadDefaults.launchArgumentFullscreen() {
                Self.launchLayoutApplied = true
                launchFullscreenOverride = forced
            }
            DisplayOrientation.apply(isLocked: lockGameOrientation)
        }
        .onDisappear {
            // The emulator screen was popped/dismissed (exit menu item or a
            // programmatic dismiss after the app exited). Kill the guest app in
            // lockstep with closing the screen. Drop the exit handler first so
            // the kill's logon doesn't bounce back into a dismiss. SwiftUI's
            // onDisappear fires on navigation removal but not on app
            // backgrounding (that path pauses via scenePhase), so this cleanly
            // means "screen closed". No-op if the app already exited.
            EKA2L1Bridge.shared.setAppExitHandler(nil)
            EKA2L1Bridge.shared.closeRunningApp()
            UIApplication.shared.isIdleTimerDisabled = wasIdleTimerDisabled
            isEditingKeypad = false
            isEditingDisplay = false
            DisplayOrientation.unlock()
        }
        .onReceive(NotificationCenter.default.publisher(for: .eka2l1GuestScreenModeChanged)) { note in
            // A saved per-app mode is only applied once the app takes focus, after onAppLaunch.
            refreshGuestScreenModes()
            if let mode = note.userInfo?["mode"] as? Int {
                guestScreenMode = mode
            }
        }
        .onReceive(NotificationCenter.default.publisher(for: .eka2l1StateHotkey)) { note in
            switch note.userInfo?["scan"] as? UInt32 {
            case HostScan.saveState: saveState()
            case HostScan.loadState: loadLatestState()
            default: break
            }
        }
        .toast(message: $toastMessage, duration: 2)
        .onReceive(NotificationCenter.default.publisher(for: .eka2l1RemoteCloseApp)) { _ in
            guestFatalDetails = nil
            EKA2L1Bridge.shared.closeRunningApp()
            dismiss()
        }
        .alert("emulator.guestFatal", isPresented: Binding(
            get: { guestFatalDetails != nil },
            set: { isPresented in
                if !isPresented {
                    guestFatalDetails = nil
                }
            }
        )) {
            Button("common.ok") {
                guestFatalDetails = nil
                dismiss()
            }
        } message: {
            Text(guestFatalDetails ?? "")
        }
        .alert("emulator.notice", isPresented: Binding(
            get: { sessionMessage != nil },
            set: { isPresented in
                if !isPresented {
                    sessionMessage = nil
                }
            }
        )) {
            Button("common.ok") { sessionMessage = nil }
        } message: {
            Text(sessionMessage ?? "")
        }
    }

    // MARK: Keypad overlay

    private func refreshGuestScreenModes() {
        let snapshot = EKA2L1Bridge.shared.guestScreenModeSnapshot()
        guestScreenModes = snapshot.modes
        guestScreenMode = snapshot.current
    }

    @ViewBuilder private func keypadOverlay(
        in size: CGSize,
        safeAreaInsets: EdgeInsets,
        controlSize: CGSize,
        configuration: KeypadLayoutConfiguration
    ) -> some View {
        if isEditingDisplay {
            // The keypad is hidden while the picture is being placed: it would
            // sit on top of what the user is trying to see.
            DisplayLayoutEditor(
                size: size,
                safeAreaInsets: safeAreaInsets,
                configuration: editingDisplayBinding(in: size),
                pictureFrame: { hostProxy.viewController?.guestPictureFrame ?? .zero },
                onReset: {
                    editingDisplayLayout = .standard(landscape: size.width > size.height)
                    layoutResetImpacts += 1
                },
                onDone: finishEditingDisplayLayout
            )
            .hapticImpact(.medium, trigger: layoutResetImpacts)
        } else if isEditingKeypad {
            KeypadLayoutEditor(
                size: size,
                controlSize: controlSize,
                safeAreaInsets: safeAreaInsets,
                configuration: editingLayoutBinding(
                    in: size,
                    safeAreaInsets: safeAreaInsets
                ),
                dpadMode: $dpadMode,
                opacity: $keypadOpacity,
                hapticsEnabled: $keypadHapticsEnabled,
                fullScreen: fullscreenSelection,
                actions: menuActions,
                onReset: {
                    editingKeypadLayout = .classicDefault(
                        in: size,
                        safeAreaInsets: safeAreaInsets
                    )
                    layoutResetImpacts += 1
                },
                onDone: finishEditingKeypadLayout
            )
            .hapticImpact(.medium, trigger: layoutResetImpacts)
        } else {
            VirtualKeypad(
                size: size,
                controlSize: controlSize,
                configuration: configuration,
                dpadMode: dpadMode,
                fullScreen: isFullscreen,
                actions: menuActions
            )
            .opacity(keypadOpacity)
            .environment(\.keypadHapticsEnabled, keypadHapticsEnabled)
        }
    }

    private func keypadConfiguration(
        in size: CGSize,
        safeAreaInsets: EdgeInsets
    ) -> KeypadLayoutConfiguration {
        let rawValue = size.width > size.height ? landscapeKeypadLayout : portraitKeypadLayout
        return .decoded(
            rawValue,
            defaultFor: size,
            safeAreaInsets: safeAreaInsets
        )
    }

    private func editingLayoutBinding(
        in size: CGSize,
        safeAreaInsets: EdgeInsets
    ) -> Binding<KeypadLayoutConfiguration> {
        Binding(
            get: {
                editingKeypadLayout ?? keypadConfiguration(
                    in: size,
                    safeAreaInsets: safeAreaInsets
                )
            },
            set: { editingKeypadLayout = $0 }
        )
    }

    private func displayConfiguration(in size: CGSize) -> DisplayLayoutConfiguration {
        if isEditingDisplay, let editingDisplayLayout {
            return editingDisplayLayout
        }
        let landscape = size.width > size.height
        return .decoded(landscape ? landscapeDisplayLayout : portraitDisplayLayout,
                        landscape: landscape)
    }

    private func editingDisplayBinding(in size: CGSize) -> Binding<DisplayLayoutConfiguration> {
        Binding(
            get: { editingDisplayLayout ?? displayConfiguration(in: size) },
            set: { editingDisplayLayout = $0 }
        )
    }

    private func beginEditingDisplayLayout() {
        let size = screenSize
        guard !isFullscreen, size.width > 0, size.height > 0 else { return }
        editingLandscape = size.width > size.height
        editingDisplayLayout = displayConfiguration(in: size)
        isEditingDisplay = true
        hostProxy.viewController?.setHardwareKeyboardCaptureEnabled(false)
        DisplayOrientation.lockCurrent()
    }

    private func finishEditingDisplayLayout() {
        guard let configuration = editingDisplayLayout else { return }
        if editingLandscape {
            landscapeDisplayLayout = configuration.encoded()
        } else {
            portraitDisplayLayout = configuration.encoded()
        }
        editingDisplayLayout = nil
        isEditingDisplay = false
        hostProxy.viewController?.setHardwareKeyboardCaptureEnabled(true)
        DisplayOrientation.apply(isLocked: lockGameOrientation)
    }

    private func beginEditingKeypadLayout() {
        let size = screenSize
        guard size.width > 0, size.height > 0 else { return }
        editingLandscape = size.width > size.height
        editingKeypadLayout = keypadConfiguration(
            in: size,
            safeAreaInsets: screenSafeAreaInsets
        )
        isEditingKeypad = true
        hostProxy.viewController?.setHardwareKeyboardCaptureEnabled(false)
        DisplayOrientation.lockCurrent()
    }

    private func finishEditingKeypadLayout() {
        guard let configuration = editingKeypadLayout else { return }
        if editingLandscape {
            landscapeKeypadLayout = configuration.encoded()
        } else {
            portraitKeypadLayout = configuration.encoded()
        }
        editingKeypadLayout = nil
        isEditingKeypad = false
        hostProxy.viewController?.setHardwareKeyboardCaptureEnabled(true)
        DisplayOrientation.apply(isLocked: lockGameOrientation)
    }

    private func constrainKeypadLayoutToWindow(
        in size: CGSize,
        safeAreaInsets: EdgeInsets
    ) {
        guard size.width > 0, size.height > 0 else { return }

        if isEditingKeypad {
            var configuration = editingKeypadLayout ?? keypadConfiguration(
                in: size,
                safeAreaInsets: safeAreaInsets
            )
            configuration.constrainElementsToWindow(
                in: size,
                safeAreaInsets: safeAreaInsets
            )
            editingKeypadLayout = configuration
            return
        }

        let isLandscape = size.width > size.height
        let rawValue = isLandscape ? landscapeKeypadLayout : portraitKeypadLayout
        var configuration = KeypadLayoutConfiguration.decoded(
            rawValue,
            defaultFor: size,
            safeAreaInsets: safeAreaInsets
        )
        configuration.constrainElementsToWindow(
            in: size,
            safeAreaInsets: safeAreaInsets
        )
        let encoded = configuration.encoded()

        if isLandscape {
            if encoded != landscapeKeypadLayout {
                landscapeKeypadLayout = encoded
            }
        } else if encoded != portraitKeypadLayout {
            portraitKeypadLayout = encoded
        }
    }

    // MARK: Save states

    private func showSaveStates() {
        guard !isEditingLayout else { return }
        saveStates = EKA2L1Bridge.shared.saveStates()
        showsSaveStates = true
    }

    private func saveState() {
        runStateOperation(success: String(localized: "state.saved")) {
            await EKA2L1Bridge.shared.saveState()
        }
    }

    private func loadState(_ identifier: UInt64) {
        showsSaveStates = false
        runStateOperation(success: String(localized: "state.loaded")) {
            await EKA2L1Bridge.shared.loadState(identifier)
        }
    }

    private func loadLatestState() {
        guard let latest = EKA2L1Bridge.shared.saveStates().last else {
            toastMessage = String(localized: "state.error.empty")
            return
        }
        loadState(latest.identifier)
    }

    private func runStateOperation(success: String, _ operation: @escaping () async -> EKA2L1StateResult) {
        guard !stateOperationRunning, !isEditingLayout else { return }
        stateOperationRunning = true
        Task {
            let result = await operation()
            stateOperationRunning = false
            switch result {
            case .success: toastMessage = success
            case .empty: toastMessage = String(localized: "state.error.empty")
            case .objectsChanged: toastMessage = String(localized: "state.error.objectsChanged")
            case .unsupported: toastMessage = String(localized: "state.error.unsupported")
            default: toastMessage = String(localized: "state.error.busy")
            }
        }
    }

    // MARK: Actions

    // drawHierarchy captures the GL/Metal layer; CALayer.render(in:) leaves it black.
    private func saveScreenshot() {
        guard let controller = hostProxy.viewController, let view = controller.viewIfLoaded else {
            sessionMessage = String(localized: "emulator.screenshot.failed")
            return
        }
        let pictureFrame = controller.guestPictureFrame.intersection(view.bounds)
        guard !pictureFrame.isEmpty else {
            sessionMessage = String(localized: "emulator.screenshot.failed")
            return
        }
        let renderer = UIGraphicsImageRenderer(size: pictureFrame.size)
        let image = renderer.image { context in
            context.cgContext.translateBy(x: -pictureFrame.minX, y: -pictureFrame.minY)
            view.drawHierarchy(in: view.bounds, afterScreenUpdates: false)
        }
        UIImageWriteToSavedPhotosAlbum(image, nil, nil, nil)
        sessionMessage = String(localized: "emulator.screenshot.saved")
    }

    // MARK: FPS overlay positioning

    private func overlayPosition(in size: CGSize) -> CGPoint {
        if fpsOverlayX >= 0, fpsOverlayY >= 0 {
            return clampedOverlayPosition(CGPoint(x: fpsOverlayX, y: fpsOverlayY), in: size)
        }
        return defaultOverlayPosition(in: size)
    }

    private func ensureOverlayPosition(in size: CGSize) {
        let point = overlayPosition(in: size)
        if point.x != fpsOverlayX || point.y != fpsOverlayY {
            fpsOverlayX = point.x
            fpsOverlayY = point.y
        }
    }

    private func defaultOverlayPosition(in size: CGSize) -> CGPoint {
        CGPoint(x: max(54, size.width - 56), y: 30)
    }

    private func clampedOverlayPosition(_ point: CGPoint, in size: CGSize) -> CGPoint {
        CGPoint(
            x: min(max(point.x, 54), max(54, size.width - 54)),
            y: min(max(point.y, 30), max(30, size.height - 30))
        )
    }
}

// MARK: - Orientation

// The emulator permits every orientation by default. The in-game switch can
// narrow this to the exact current orientation (including left-vs-right
// landscape). `AppOrientationDelegate` reads this mask from UIKit's
// nonisolated callback, hence the plain global.
nonisolated(unsafe) var lockedInterfaceOrientationMask: UIInterfaceOrientationMask = .portrait

// SwiftUI hosts every screen in system UIHostingControllers we can't subclass,
// and their supportedInterfaceOrientations otherwise caps the window at portrait
// (a navigation push settles there), so requestGeometryUpdate and autorotation
// both refuse landscape even when the app delegate allows it. Route each hosting
// controller in the live chain through the single global authority the first
// time we see it. The concrete UIHostingController<…> classes are only known at
// runtime, hence the per-class swizzle rather than a subclass or Info.plist cap.
@MainActor private var routedOrientationClasses = Set<ObjectIdentifier>()

@MainActor private func routeOrientationThroughLiveControllers(from root: UIViewController?) {
    var vc = root
    var depth = 0
    while let current = vc, depth < 12 {
        let cls: AnyClass = type(of: current)
        if routedOrientationClasses.insert(ObjectIdentifier(cls)).inserted,
           let method = class_getInstanceMethod(cls, #selector(getter: UIViewController.supportedInterfaceOrientations)) {
            let block: @convention(block) (UIViewController) -> UIInterfaceOrientationMask = { _ in
                lockedInterfaceOrientationMask
            }
            method_setImplementation(method, imp_implementationWithBlock(block))
        }
        vc = current.presentedViewController ?? current.children.last
        depth += 1
    }
}

// Pins/releases the interface orientation for the emulator screen (frame +
// keypad).
@MainActor
enum DisplayOrientation {
    static func apply(isLocked: Bool) {
        lockedInterfaceOrientationMask = isLocked ? currentOrientationMask : .all
        routeOrientationThroughLiveControllers(from: activeScene?.keyWindow?.rootViewController)
        rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
    }

    // Layout editing is tied to one orientation, so freeze the current screen
    // for the short lifetime of the editor without changing the user's switch.
    static func lockCurrent() {
        lockedInterfaceOrientationMask = currentOrientationMask
        routeOrientationThroughLiveControllers(from: activeScene?.keyWindow?.rootViewController)
        rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
    }

    // Release back to portrait when leaving the emulator (home screen is
    // portrait-only).
    static func unlock() {
        lockedInterfaceOrientationMask = .portrait
        request(landscape: false)
    }

    private static func request(landscape: Bool) {
        guard let scene = activeScene else { return }
        routeOrientationThroughLiveControllers(from: scene.keyWindow?.rootViewController)
        rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
        scene.requestGeometryUpdate(.iOS(interfaceOrientations: landscape ? .landscape : .portrait))
        // The request is rejected while a navigation transition is running (the
        // emulator screen is usually mid-push), so confirm after it settles and
        // re-request once if it didn't stick.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.7) {
            guard let scene = activeScene,
                  scene.interfaceOrientation.isLandscape != landscape else { return }
            routeOrientationThroughLiveControllers(from: scene.keyWindow?.rootViewController)
            scene.requestGeometryUpdate(.iOS(interfaceOrientations: landscape ? .landscape : .portrait))
        }
    }

    private static var activeScene: UIWindowScene? {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
            .filter { $0.session.role == .windowApplication }
        return scenes.first { $0.activationState == .foregroundActive } ?? scenes.first
    }

    private static var rootViewController: UIViewController? {
        activeScene?.keyWindow?.rootViewController
    }

    private static var currentOrientationMask: UIInterfaceOrientationMask {
        guard let orientation = activeScene?.interfaceOrientation else {
            return .portrait
        }
        switch orientation {
        case .portrait: return .portrait
        case .portraitUpsideDown: return .portraitUpsideDown
        case .landscapeLeft: return .landscapeLeft
        case .landscapeRight: return .landscapeRight
        default: return .portrait
        }
    }
}

// MARK: - FPS overlay

private struct FPSOverlay: View {
    private let timer = Timer.publish(every: 1, on: .main, in: .common).autoconnect()

    @State private var fps = 0
    @State private var previousFrameCount: UInt64 = 0
    @State private var previousTimestamp = Date()

    var body: some View {
        Text(verbatim: "\(fps) FPS")
            .font(.system(size: 13, weight: .semibold, design: .monospaced))
            .foregroundStyle(.white)
            .padding(.horizontal, 10)
            .frame(width: 88, height: 34)
            .background(.black.opacity(0.62), in: RoundedRectangle(cornerRadius: 8, style: .continuous))
            .overlay(
                RoundedRectangle(cornerRadius: 8, style: .continuous)
                    .stroke(.white.opacity(0.25), lineWidth: 1)
            )
            .contentShape(Rectangle())
            .onAppear(perform: resetSample)
            .onReceive(timer) { now in
                let frameCount = EKA2L1Bridge.shared.renderedFrameCount()
                let elapsed = max(now.timeIntervalSince(previousTimestamp), 0.001)
                let renderedFrames = frameCount >= previousFrameCount ? frameCount - previousFrameCount : 0
                fps = Int((Double(renderedFrames) / elapsed).rounded())
                previousFrameCount = frameCount
                previousTimestamp = now
            }
    }

    private func resetSample() {
        previousFrameCount = EKA2L1Bridge.shared.renderedFrameCount()
        previousTimestamp = Date()
        fps = 0
    }
}

// MARK: - UIKit bridge

// Lets the SwiftUI screen reach the hosted controller (for the render-view
// screenshot) without retaining it.
@MainActor
final class EmulatorHostProxy {
    weak var viewController: EmulatorViewController?
}

private struct EmulatorControllerView: UIViewControllerRepresentable {
    let uid: UInt32
    let host: EmulatorHostProxy
    let fullscreenLayout: Bool
    let displayLayout: DisplayLayoutConfiguration
    // Screen-space regions covered by keypad elements; the render view yields
    // touches there so the keys (drawn above it) receive them.
    let keypadHitRegions: [CGRect]
    let onAppLaunch: (Bool) -> Void
    let onAppExit: (String?) -> Void

    func makeUIViewController(context: Context) -> EmulatorViewController {
        let controller = EmulatorViewController(uid: uid)
        controller.onAppLaunch = onAppLaunch
        controller.onAppExit = onAppExit
        controller.fullscreenLayout = fullscreenLayout
        controller.displayLayout = displayLayout
        controller.keypadHitRegions = keypadHitRegions
        host.viewController = controller
        return controller
    }

    func updateUIViewController(_ uiViewController: EmulatorViewController, context: Context) {
        uiViewController.onAppLaunch = onAppLaunch
        uiViewController.onAppExit = onAppExit
        uiViewController.fullscreenLayout = fullscreenLayout
        uiViewController.displayLayout = displayLayout
        uiViewController.keypadHitRegions = keypadHitRegions
        host.viewController = uiViewController
    }
}
