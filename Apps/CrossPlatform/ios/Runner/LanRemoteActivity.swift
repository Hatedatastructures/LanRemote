import AVFoundation
import CoreHaptics
import Flutter
import GameController
import UIKit

/// 平台消息和通知统一在主线程投递。最后一个 Dart 订阅取消后不再持有回调。
final class NativeEventStream: NSObject, FlutterStreamHandler {
  private var Sink: FlutterEventSink?
  var Initial: (() -> [String: Any]?)?

  func onListen(withArguments arguments: Any?, eventSink events: @escaping FlutterEventSink) -> FlutterError? {
    Sink = events
    if let Value = Initial?() { events(Value) }
    return nil
  }

  func onCancel(withArguments arguments: Any?) -> FlutterError? {
    Sink = nil
    return nil
  }

  func Send(_ Value: [String: Any]) {
    Sink?(Value)
  }
}

/// iOS 通知降级、外接手柄与音频打断。
final class LanRemoteNativeBridges: NSObject {
  private let AudioEvents = NativeEventStream()
  private let GamepadEvents = NativeEventStream()
  private lazy var Rumble = UIImpactFeedbackGenerator(style: .medium)
  private var Slots: [ObjectIdentifier: Int] = [:]
  private var MicMuted: Bool = true

  func Register(With Registrar: FlutterPluginRegistrar) {
    let Messenger = Registrar.messenger()
    let NotifChannel = FlutterMethodChannel(name: "lanremote/notifications", binaryMessenger: Messenger)
    NotifChannel.setMethodCallHandler(HandleNotifications)

    FlutterMethodChannel(name: "lanremote/audio", binaryMessenger: Messenger)
      .setMethodCallHandler(HandleAudio)
    FlutterEventChannel(name: "lanremote/audio_events", binaryMessenger: Messenger)
      .setStreamHandler(AudioEvents)
    FlutterMethodChannel(name: "lanremote/gamepad", binaryMessenger: Messenger)
      .setMethodCallHandler(HandleGamepad)
    FlutterEventChannel(name: "lanremote/gamepad_events", binaryMessenger: Messenger)
      .setStreamHandler(GamepadEvents)

    NotificationCenter.default.removeObserver(self)
    NotificationCenter.default.addObserver(self, selector: #selector(HandleAudioInterruption(_:)),
      name: AVAudioSession.interruptionNotification, object: nil)
    NotificationCenter.default.addObserver(self, selector: #selector(HandleAudioRouteChange(_:)),
      name: AVAudioSession.routeChangeNotification, object: nil)
    NotificationCenter.default.addObserver(self, selector: #selector(HandleControllerConnected(_:)),
      name: .GCControllerDidConnect, object: nil)
    for Device in GCController.controllers() { _ = Slot(Device) }
    NotificationCenter.default.addObserver(self, selector: #selector(HandleControllerDisconnected(_:)),
      name: .GCControllerDidDisconnect, object: nil)
  }

  private func HandleNotifications(_ Call: FlutterMethodCall, Result: @escaping FlutterResult) {
    switch Call.method {
    case "hasPermission":
      Result(true)
    case "requestPermission":
      Result(true)
    case "consumePendingLink":
      Result(nil)
    case "notify":
      // 无灵动岛或低于 iOS 16.1 时安全降级，由应用内任务中心接管展示。
      Result(true)
    case "cancel", "cancelAll":
      Result(nil)
    default:
      Result(FlutterMethodNotImplemented)
    }
  }

  private func HandleAudio(_ Call: FlutterMethodCall, Result: @escaping FlutterResult) {
    switch Call.method {
    case "status":
      Result(["muted": MicMuted, "hasMicPermission": AVAudioSession.sharedInstance().recordPermission == .granted, "reason": "query"])
    case "requestMicPermission":
      AVAudioSession.sharedInstance().requestRecordPermission { Granted in
        DispatchQueue.main.async { Result(Granted) }
      }
    case "setMicMuted":
      let Args = Call.arguments as? [String: Any]
      let TargetMuted = (Args?["muted"] as? Bool) ?? true
      if !TargetMuted && AVAudioSession.sharedInstance().recordPermission != .granted {
        MicMuted = true
        Result(["muted": true, "hasMicPermission": false, "reason": "permission_required"])
        return
      }
      MicMuted = TargetMuted
      Result(["muted": MicMuted, "hasMicPermission": AVAudioSession.sharedInstance().recordPermission == .granted, "reason": "updated"])
    default:
      Result(FlutterMethodNotImplemented)
    }
  }

  private func HandleGamepad(_ Call: FlutterMethodCall, Result: @escaping FlutterResult) {
    switch Call.method {
    case "listDevices":
      let Controllers = GCController.controllers().enumerated().map { Index, Dev in
        ["deviceId": Index, "slot": Slot(Dev), "name": Dev.vendorName ?? "Controller \(Index)"] as [String: Any]
      }
      Result(Controllers)
    case "rumble":
      if CHHapticEngine.capabilitiesForHardware().supportsHaptics {
        Rumble.impactOccurred()
        Rumble.prepare()
        Result(true)
      } else {
        Result(false)
      }
    default:
      Result(FlutterMethodNotImplemented)
    }
  }

  private func Mute(_ Reason: String) {
    DispatchQueue.main.async { [weak self] in
      self?.MicMuted = true
      self?.AudioEvents.Send(["muted": true, "reason": Reason])
    }
  }

  @objc private func HandleAudioInterruption(_ Note: Notification) {
    Mute("audio_focus_lost")
  }

  @objc private func HandleAudioRouteChange(_ Note: Notification) {
    guard let Raw = Note.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt,
          let Reason = AVAudioSession.RouteChangeReason(rawValue: Raw),
          Reason == .oldDeviceUnavailable else { return }
    Mute("route_disconnected")
  }

  private func Slot(_ Device: GCController) -> Int {
    let Key = ObjectIdentifier(Device)
    if let Known = Slots[Key] { return Known }
    var Free = 0
    while Slots.values.contains(Free) { Free += 1 }
    Slots[Key] = Free
    return Free
  }

  @objc private func HandleControllerConnected(_ Note: Notification) {
    guard let Device = Note.object as? GCController else { return }
    DispatchQueue.main.async { [weak self] in
      guard let self = self else { return }
      self.GamepadEvents.Send(["type": "connected", "slot": self.Slot(Device)])
    }
  }

  @objc private func HandleControllerDisconnected(_ Note: Notification) {
    guard let Device = Note.object as? GCController else { return }
    DispatchQueue.main.async { [weak self] in
      guard let self = self, let Index = self.Slots.removeValue(forKey: ObjectIdentifier(Device)) else { return }
      self.GamepadEvents.Send(["type": "disconnected", "slot": Index])
    }
  }
}
