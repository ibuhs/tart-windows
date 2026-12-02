import Cocoa
import AVFoundation
import Darwin

enum Feed {
    case live
    case testPattern
}

enum BridgeEvent {
    case ready
    case viewerOpened
    case viewerClosed
    case cameraStatus(String)
    case ended
}

final class BridgeRun {
    let feed: Feed
    let state: URL
    private let webcam = Webcam()
    private let worker = Process()
    private let requests = Pipe(), replies = Pipe()
    private let lock = NSLock()
    private var stopped = false
    var notify: (BridgeEvent) -> Void = { _ in }

    init(feed: Feed, state: URL) { self.feed = feed; self.state = state }

    func start() throws {
        guard let script = Bundle.main.url(forResource: "relay", withExtension: "py") else {
            throw NSError(domain: "Tart Camera", code: 1, userInfo: [NSLocalizedDescriptionKey: "The video relay is missing."])
        }
        worker.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
        worker.arguments = ["-I", "-B", script.path, state.path]
        worker.standardInput = replies
        worker.standardOutput = requests
        webcam.report = { [weak self] message in self?.notify(.cameraStatus(message)) }
        try worker.run()
        DispatchQueue.global(qos: .userInitiated).async { [self] in
            var pending = Data()
            var sequence = 0
            var activity: NSObjectProtocol?
            defer {
                if let activity { ProcessInfo.processInfo.endActivity(activity) }
                if feed == .live { webcam.stop() }
                try? replies.fileHandleForWriting.close()
                notify(.ended)
            }
            do {
                while true {
                    let chunk = requests.fileHandleForReading.availableData
                    if chunk.isEmpty { return }
                    pending.append(chunk)
                    while let end = pending.firstIndex(of: 10) {
                        let op = String(decoding: pending[..<end], as: UTF8.self)
                        pending.removeSubrange(...end)
                        lock.lock()
                        if stopped { lock.unlock(); return }
                        if op == "OPEN" {
                            notify(.viewerOpened)
                            if feed == .live { webcam.start() }
                        }
                        lock.unlock()
                        switch op {
                        case "READY":
                            notify(.ready)
                        case "CLOSE":
                            if let activity {
                                ProcessInfo.processInfo.endActivity(activity)
                            }
                            activity = nil
                            if feed == .live { webcam.stop() }
                            notify(.viewerClosed)
                        case "OPEN":
                            activity = ProcessInfo.processInfo.beginActivity(
                                options: [.userInitiatedAllowingIdleSystemSleep, .latencyCritical],
                                reason: "Delivering video to a Windows camera viewer"
                            )
                        case "FRAME":
                            let bytes = feed == .live ? webcam.frame() : Video.pattern(sequence)
                            try replies.fileHandleForWriting.write(contentsOf: bytes)
                            sequence = (sequence + 1) % 54
                        default:
                            return
                        }
                    }
                }
            } catch { return }
        }
    }

    func stop() {
        lock.lock()
        stopped = true
        lock.unlock()
        if feed == .live { webcam.stop() }
        if worker.isRunning {
            worker.terminate()
            worker.waitUntilExit()
        }
    }
}

enum SharingStatus: Equatable {
    case off
    case checkingPermission
    case permissionDenied
    case starting(Feed)
    case waiting(Feed)
    case openingCamera
    case streaming(Feed)
    case cameraIssue(String)
    case relayIssue(String)

    var title: String {
        switch self {
        case .off: "Sharing is off"
        case .checkingPermission: "Live camera permission"
        case .permissionDenied: "Camera access denied"
        case .starting(.live): "Live camera · Starting"
        case .starting(.testPattern): "Test pattern · Starting"
        case .waiting(.live): "Live camera · Waiting for Windows"
        case .waiting(.testPattern): "Test pattern · Waiting for Windows"
        case .openingCamera: "Live camera · Opening Anker C200"
        case .streaming(.live): "Live camera · Sending video"
        case .streaming(.testPattern): "Test pattern · Sending moving bars"
        case .cameraIssue: "Live camera unavailable"
        case .relayIssue: "Camera sharing stopped"
        }
    }

    var detail: String {
        switch self {
        case .off: "Choose live camera or test pattern below."
        case .checkingPermission: "Allow camera access if macOS asks."
        case .permissionDenied: "Allow Tart Camera in System Settings → Privacy & Security → Camera, then choose Share Live Camera."
        case .starting: "Starting the connection for your paired Windows VM."
        case .waiting: "Open or reselect Tart Camera in your Windows app."
        case .openingCamera: "A Windows app requested video. The Anker C200 is starting."
        case .streaming(.live): "The Anker C200 is sending video to Windows."
        case .streaming(.testPattern): "Windows is receiving synthetic moving bars."
        case let .cameraIssue(message), let .relayIssue(message): message
        }
    }

    var menuTitle: String {
        switch self {
        case .off: "Tart Camera"
        case .checkingPermission, .permissionDenied: "Tart Camera · Permission"
        case .starting(.live), .waiting(.live), .openingCamera: "Tart Camera · Waiting"
        case .streaming(.live): "Tart Camera · Live"
        case .starting(.testPattern), .waiting(.testPattern), .streaming(.testPattern): "Tart Camera · Test"
        case .cameraIssue, .relayIssue: "Tart Camera · Issue"
        }
    }
}

final class App: NSObject, NSApplicationDelegate {
    private let panel = NSWindow(contentRect: NSMakeRect(0, 0, 480, 250),
                                 styleMask: [.titled, .closable], backing: .buffered, defer: false)
    private let statusTitle = NSTextField(labelWithString: "")
    private let statusDetail = NSTextField(wrappingLabelWithString: "")
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let liveButton = NSButton(title: "Share Live Camera", target: nil, action: nil)
    private let testButton = NSButton(title: "Send Test Pattern", target: nil, action: nil)
    private let stopButton = NSButton(title: "Stop Sharing", target: nil, action: nil)
    private let menuStatus = NSMenuItem(title: "", action: nil, keyEquivalent: "")
    private var run: BridgeRun?
    private var intent = 0
    private var viewerOpen = false
    private var status = SharingStatus.off
    private var state = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/Tart Camera/win11-arm")

    func applicationDidFinishLaunching(_ notification: Notification) {
        signal(SIGPIPE, SIG_IGN)
        let args = Array(CommandLine.arguments.dropFirst())
        if let index = args.firstIndex(of: "--state-dir"), args.indices.contains(index + 1) {
            state = URL(fileURLWithPath: args[index + 1])
        }
        configureControls()
        configureMenu()
        update(.off)
        if args.contains("--pattern") {
            sharePattern()
        } else {
            showControls()
            if args.contains("--share-anker") {
                DispatchQueue.main.async { self.shareCamera() }
            }
        }
    }

    private func configureControls() {
        panel.title = "Tart Camera"
        panel.isReleasedWhenClosed = false
        statusTitle.font = .systemFont(ofSize: 17, weight: .semibold)
        statusDetail.textColor = .secondaryLabelColor
        statusDetail.preferredMaxLayoutWidth = panel.contentRect(forFrameRect: panel.frame).width - 40

        liveButton.target = self
        liveButton.action = #selector(shareCamera)
        testButton.target = self
        testButton.action = #selector(sharePattern)
        stopButton.target = self
        stopButton.action = #selector(stopSharing)

        let preview = NSTextField(labelWithString: "Preview the feed by choosing Tart Camera in a Windows app.")
        preview.textColor = .secondaryLabelColor
        let content = NSStackView(views: [
            statusTitle,
            statusDetail,
            actionRow(liveButton, description: "Anker PowerConf C200"),
            actionRow(testButton, description: "Synthetic gray bars"),
            stopButton,
            preview,
        ])
        content.orientation = .vertical
        content.alignment = .leading
        content.spacing = 10
        content.setCustomSpacing(18, after: statusDetail)
        content.setCustomSpacing(14, after: stopButton)
        content.translatesAutoresizingMaskIntoConstraints = false
        guard let view = panel.contentView else { return }
        view.addSubview(content)
        NSLayoutConstraint.activate([
            content.leadingAnchor.constraint(equalTo: view.leadingAnchor, constant: 20),
            content.trailingAnchor.constraint(equalTo: view.trailingAnchor, constant: -20),
            content.topAnchor.constraint(equalTo: view.topAnchor, constant: 20),
            content.bottomAnchor.constraint(lessThanOrEqualTo: view.bottomAnchor, constant: -20),
            statusDetail.widthAnchor.constraint(equalTo: content.widthAnchor),
            statusTitle.widthAnchor.constraint(lessThanOrEqualTo: content.widthAnchor),
            preview.widthAnchor.constraint(lessThanOrEqualTo: content.widthAnchor),
        ])
        panel.center()
    }

    private func actionRow(_ button: NSButton, description: String) -> NSStackView {
        let description = NSTextField(labelWithString: description)
        description.textColor = .secondaryLabelColor
        let row = NSStackView(views: [button, description])
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 12
        button.widthAnchor.constraint(equalToConstant: 148).isActive = true
        return row
    }

    private func configureMenu() {
        let menu = NSMenu()
        menu.addItem(menuStatus)
        menu.addItem(.separator())
        for (title, action) in [
            ("Show Camera Controls", #selector(showControls)),
            ("Share Live Camera", #selector(shareCamera)),
            ("Send Test Pattern", #selector(sharePattern)),
            ("Stop Sharing", #selector(stopSharing)),
            ("Quit Tart Camera", #selector(quit)),
        ] {
            menu.addItem(withTitle: title, action: action, keyEquivalent: "").target = self
        }
        item.menu = menu
    }

    @objc func showControls() {
        panel.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    private func update(_ status: SharingStatus) {
        self.status = status
        statusTitle.stringValue = status.title
        statusDetail.stringValue = status.detail
        menuStatus.title = status.title
        item.button?.title = status.menuTitle
        liveButton.isEnabled = status != .checkingPermission && run?.feed != .live
        testButton.isEnabled = run?.feed != .testPattern
        stopButton.isEnabled = status == .checkingPermission || run != nil
        NSLog("%@: %@", status.title, status.detail)
    }

    @objc func shareCamera() {
        guard status != .checkingPermission, run?.feed != .live else { return }
        resetRun()
        update(.checkingPermission)
        let expected = intent
        AVCaptureDevice.requestAccess(for: .video) { [weak self] allowed in
            DispatchQueue.main.async {
                guard let self, self.intent == expected else { return }
                if allowed {
                    self.begin(.live)
                } else {
                    self.update(.permissionDenied)
                }
            }
        }
    }

    @objc func sharePattern() {
        guard run?.feed != .testPattern else { return }
        resetRun()
        begin(.testPattern)
    }

    private func begin(_ feed: Feed) {
        let current = BridgeRun(feed: feed, state: state)
        run = current
        update(.starting(feed))
        current.notify = { [weak self, weak current] event in
            DispatchQueue.main.async {
                guard let self, let current, self.run === current else { return }
                self.receive(event, from: current)
            }
        }
        do {
            try current.start()
        } catch {
            run = nil
            update(.relayIssue(error.localizedDescription))
        }
    }

    private func receive(_ event: BridgeEvent, from current: BridgeRun) {
        switch event {
        case .ready, .viewerClosed:
            viewerOpen = false
            update(.waiting(current.feed))
        case .viewerOpened:
            viewerOpen = true
            update(current.feed == .live ? .openingCamera : .streaming(.testPattern))
        case let .cameraStatus(message):
            guard viewerOpen, current.feed == .live else { return }
            // Webcam reports its first usable camera frame through its existing callback.
            if message == "Sending live Anker video to Windows." {
                update(.streaming(.live))
            } else {
                update(.cameraIssue(message))
            }
        case .ended:
            viewerOpen = false
            run = nil
            update(.relayIssue("Check that Windows is running and the camera pairing is set up."))
        }
    }

    private func resetRun() {
        intent += 1
        let previous = run
        run = nil
        viewerOpen = false
        previous?.stop()
    }

    @objc func stopSharing() {
        resetRun()
        update(.off)
    }

    @objc func quit() { NSApp.terminate(nil) }
    func applicationWillTerminate(_ notification: Notification) { resetRun() }
}

let application = NSApplication.shared
let delegate = App()
application.delegate = delegate
application.setActivationPolicy(.accessory)
application.run()
