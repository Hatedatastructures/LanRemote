import AVFoundation
import CoreHaptics
import Flutter
import GameController
import UIKit

#if canImport(ActivityKit)
import ActivityKit
#endif

/// iOS 扩展桥接：管理 Live Activity 任务进展、外接手柄连接与音频打断静音治理。
final class LanRemoteNativeBridges: NSObject {
  private var AudioChannel: FlutterMethodChannel?
  private var GamepadChannel: FlutterMethodChannel?
  private var MicMuted: Bool = true

  func Register(With Registrar: FlutterPluginRegistrar) {
    let Messenger = Registrar.messenger()
    let NotifChannel = FlutterMethodChannel(name: "lanremote/notifications", binaryMessenger: Messenger)
    NotifChannel.setMethodCallHandler(HandleNotifications)

    let Audio = FlutterMethodChannel(name: "lanremote/audio", binaryMessenger: Messenger)
    Audio.setMethodCallHandler(HandleAudio)
    AudioChannel = Audio

    let Pad = FlutterMethodChannel(name: "lanremote/gamepad", binaryMessenger: Messenger)
    Pad.setMethodCallHandler(HandleGamepad)
    GamepadChannel = Pad

    NotificationCenter.default.addObserver(self, selector: #selector(HandleAudioInterruption(_:)),
      name: AVAudioSession.interruptionNotification, object: nil)
    NotificationCenter.default.addObserver(self, selector: #selector(HandleAudioRouteChange(_:)),
      name: AVAudioSession.routeChangeNotification, object: nil)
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
        ["deviceId": Index, "slot": Index, "name": Dev.vendorName ?? "Controller \(Index)"] as [String: Any]
      }
      Result(Controllers)
    case "rumble":
      if CHHapticEngine.capabilitiesForHardware().supportsHaptics {
        UIImpactFeedbackGenerator(style: .medium).impactOccurred()
        Result(true)
      } else {
        Result(false)
      }
    default:
      Result(FlutterMethodNotImplemented)
    }
  }

  @objc private func HandleAudioInterruption(_ Note: Notification) {
    // 来电或系统音频打断后立即回落静音，不自动恢复开麦。
    MicMuted = true
    AudioChannel?.invokeMethod("onRouteEvent", arguments: ["muted": true, "reason": "audio_focus_lost"])
  }

  @objc private func HandleAudioRouteChange(_ Note: Notification) {
    guard let Raw = Note.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt,
          let Reason = AVAudioSession.RouteChangeReason(rawValue: Raw),
          Reason == .oldDeviceUnavailable else { return }
    MicMuted = true
    AudioChannel?.invokeMethod("onRouteEvent", arguments: ["muted": true, "reason": "route_disconnected"])
  }

  @objc private func HandleControllerDisconnected(_ Note: Notification) {
    GamepadChannel?.invokeMethod("onGamepadDisconnected", arguments: ["slot": 0])
  }
}
