import Flutter
import UIKit
import Security
import Network

@main
@objc class AppDelegate: FlutterAppDelegate, FlutterImplicitEngineDelegate, UIDocumentPickerDelegate {
  private var ExportResult: FlutterResult?
  private var PathMonitor: NWPathMonitor?
  private let NetworkEvents = NativeEventStream()
  private var CurrentNetwork: String?
  private var SnapshotCovers: [ObjectIdentifier: UIView] = [:]
  private let NativeBridges = LanRemoteNativeBridges()
  private var Inbox: URL {
    FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0].appendingPathComponent("Inbox")
  }
  override func application(
    _ application: UIApplication,
    didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]?
  ) -> Bool {
    NotificationCenter.default.addObserver(self, selector: #selector(HideSnapshot(_:)),
      name: UIScene.willDeactivateNotification, object: nil)
    NotificationCenter.default.addObserver(self, selector: #selector(RestoreSnapshot(_:)),
      name: UIScene.didActivateNotification, object: nil)
    return super.application(application, didFinishLaunchingWithOptions: launchOptions)
  }

  @objc private func HideSnapshot(_ Note: Notification) {
    guard let Scene = Note.object as? UIWindowScene else { return }
    for Window in Scene.windows where Window.isKeyWindow {
      let Key = ObjectIdentifier(Window)
      guard SnapshotCovers[Key] == nil else { continue }
      let Cover = UIView(frame: Window.bounds)
      Cover.autoresizingMask = [.flexibleWidth, .flexibleHeight]
      Cover.backgroundColor = .systemBackground
      Window.addSubview(Cover)
      SnapshotCovers[Key] = Cover
    }
  }

  @objc private func RestoreSnapshot(_ Note: Notification) {
    guard let Scene = Note.object as? UIWindowScene else { return }
    for Window in Scene.windows { SnapshotCovers.removeValue(forKey: ObjectIdentifier(Window))?.removeFromSuperview() }
  }

  private func TrackNetwork() {
    guard PathMonitor == nil else { return }
    let Monitor = NWPathMonitor()
    Monitor.pathUpdateHandler = { [weak self] Path in
      let Kind = Path.status != .satisfied ? "offline" : Path.usesInterfaceType(.cellular) ? "cellular" :
        Path.usesInterfaceType(.wifi) ? "wifi" : Path.usesInterfaceType(.wiredEthernet) ? "ethernet" : "other"
      guard let self = self, Kind != self.CurrentNetwork else { return }
      self.CurrentNetwork = Kind
      self.NetworkEvents.Send(["network": Kind])
    }
    Monitor.start(queue: .main)
    PathMonitor = Monitor
  }

  func didInitializeImplicitFlutterEngine(_ engineBridge: FlutterImplicitEngineBridge) {
    GeneratedPluginRegistrant.register(with: engineBridge.pluginRegistry)
    guard let Registrar = engineBridge.pluginRegistry.registrar(forPlugin: "LanRemoteMobileStore") else { return }
    NativeBridges.Register(With: Registrar)
    FlutterMethodChannel(name: "lanremote/mobile_store", binaryMessenger: Registrar.messenger())
      .setMethodCallHandler(HandleStore)
    FlutterMethodChannel(name: "lanremote/documents", binaryMessenger: Registrar.messenger())
      .setMethodCallHandler(HandleDocuments)
    NetworkEvents.Initial = { [weak self] in
      self?.TrackNetwork()
      guard let Kind = self?.CurrentNetwork else { return nil }
      return ["network": Kind]
    }
    FlutterEventChannel(name: "lanremote/network_events", binaryMessenger: Registrar.messenger())
      .setStreamHandler(NetworkEvents)
    FlutterMethodChannel(name: "lanremote/conditions", binaryMessenger: Registrar.messenger())
      .setMethodCallHandler { [weak self] Call, Reply in
        guard let self = self, Call.method == "read" else { Reply(FlutterMethodNotImplemented); return }
        self.TrackNetwork()
        UIDevice.current.isBatteryMonitoringEnabled = true
        let Net = self.CurrentNetwork == "offline" ? "unknown" : (self.CurrentNetwork ?? "unknown")
        let Power = ProcessInfo.processInfo
        let Battery = UIDevice.current.batteryLevel
        var Value: [String: Any] = ["network": Net, "hot": Power.thermalState.rawValue >= ProcessInfo.ThermalState.serious.rawValue,
          "saving": Power.isLowPowerModeEnabled]
        if Battery >= 0 { Value["battery"] = Int((Battery * 100).rounded()) }
        Reply(Value)
      }
  }

  private func HandleDocuments(_ Call: FlutterMethodCall, result: @escaping FlutterResult) {
    if Call.method == "inbox" { result(Inbox.path); return }
    guard Call.method == "export" else { result(FlutterMethodNotImplemented); return }
    guard ExportResult == nil, let Args = Call.arguments as? [String: Any],
          let Path = Args["path"] as? String else {
      result(FlutterError(code: "export", message: "无法打开文件选择器。", details: nil)); return
    }
    let Source = URL(fileURLWithPath: Path).resolvingSymlinksInPath()
    guard Source.path.hasPrefix(Inbox.resolvingSymlinksInPath().path + "/"),
          FileManager.default.fileExists(atPath: Source.path),
          let Scene = UIApplication.shared.connectedScenes.compactMap({ $0 as? UIWindowScene })
            .first(where: { $0.activationState == .foregroundActive }),
          var Presenter = Scene.windows.first(where: { $0.isKeyWindow })?.rootViewController else {
      result(FlutterError(code: "export", message: "文件或当前窗口不可用。", details: nil)); return
    }
    while let Presented = Presenter.presentedViewController { Presenter = Presented }
    let Picker = UIDocumentPickerViewController(forExporting: [Source], asCopy: true)
    Picker.delegate = self
    ExportResult = result
    Presenter.present(Picker, animated: true)
  }

  func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
    ExportResult?(false)
    ExportResult = nil
  }

  func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
    ExportResult?(!urls.isEmpty)
    ExportResult = nil
  }

  private func HandleStore(_ Call: FlutterMethodCall, result: @escaping FlutterResult) {
    guard let Args = Call.arguments as? [String: Any], let Key = Args["key"] as? String,
          ["identity", "devices", "terminals", "relay", "projects", "directory", "lock", "recent", "viewports", "games",
           "tasks", "transfers", "preferences", "account", "appearance", "wallpapers_v2", "host_specs"].contains(Key) else {
      result(FlutterError(code: "key", message: "无效的存储项。", details: nil))
      return
    }
    let Query: [String: Any] = [
      kSecClass as String: kSecClassGenericPassword,
      kSecAttrService as String: "org.lanremote.mobile.store",
      kSecAttrAccount as String: Key,
    ]
    let Status: OSStatus
    switch Call.method {
    case "read":
      var Item: CFTypeRef?
      var Read = Query
      Read[kSecReturnData as String] = true
      Status = SecItemCopyMatching(Read as CFDictionary, &Item)
      if Status == errSecItemNotFound { result(nil); return }
      if Status == errSecSuccess, let Bytes = Item as? Data, let Text = String(data: Bytes, encoding: .utf8) {
        result(Text)
        return
      }
    case "write":
      guard let Text = Args["value"] as? String else {
        result(FlutterError(code: "value", message: "无效的存储内容。", details: nil))
        return
      }
      let Attributes: [String: Any] = [
        kSecValueData as String: Data(Text.utf8),
        kSecAttrAccessible as String: kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
      ]
      let Updated = SecItemUpdate(Query as CFDictionary, Attributes as CFDictionary)
      Status = Updated == errSecItemNotFound
        ? SecItemAdd(Query.merging(Attributes) { _, Value in Value } as CFDictionary, nil)
        : Updated
      if Status == errSecSuccess { result(nil); return }
    default:
      result(FlutterMethodNotImplemented)
      return
    }
    result(FlutterError(code: "storage", message: "无法访问设备安全存储，请解锁后重试。", details: nil))
  }
}
