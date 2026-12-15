import 'coloros_style.dart';
import 'dart:async';
import 'package:local_auth_android/local_auth_android.dart';
import 'package:local_auth_darwin/local_auth_darwin.dart';
import 'package:local_auth_platform_interface/local_auth_platform_interface.dart';
import 'package:material_ui/material_ui.dart';

import 'device_identity.dart';
import 'mobile_home.dart';

/// Disposes active device routes at lock time so a background reconnect cannot precede local authentication.
class MobileSecurityGate extends StatefulWidget {
  const MobileSecurityGate({super.key});
  @override
  State<MobileSecurityGate> createState() => _MobileSecurityGateState();
}

class _MobileSecurityGateState extends State<MobileSecurityGate>
    with WidgetsBindingObserver {
  final _Store = MobileStore();
  bool _Enabled = false, _Locked = true, _Known = false, _Checking = false;
  String? _Issue;
  int _LockGeneration = 0;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    unawaited(_Load());
  }

  Future<void> _Load() async {
    try {
      final Value = await _Store.Read('lock');
      if (Value != null && Value != 'on' && Value != 'off')
        throw const FormatException();
      if (mounted)
        setState(() {
          _Known = true;
          _Enabled = Value == 'on';
          _Locked = _Enabled;
          _Issue = null;
        });
    } catch (_) {
      if (mounted) setState(() => _Issue = '安全设置不可用。请解锁设备后重试。');
    }
  }

  Future<bool> _Authenticate() async {
    if (_Checking) return false;
    setState(() => _Checking = true);
    try {
      final Auth = LocalAuthPlatform.instance;
      if (!await Auth.isDeviceSupported())
        throw StateError('device credential unavailable');
      return await Auth.authenticate(
        localizedReason: '解锁 LanRemote 设备与会话',
        authMessages: const [AndroidAuthMessages(), IOSAuthMessages()],
        options: const AuthenticationOptions(
          biometricOnly: false,
          stickyAuth: false,
        ),
      );
    } catch (_) {
      if (mounted) setState(() => _Issue = '无法验证身份，请核对设备密码或生物识别设置。');
      return false;
    } finally {
      if (mounted) setState(() => _Checking = false);
    }
  }

  Future<void> _Unlock() async {
    final Epoch = _LockGeneration;
    if (await _Authenticate() &&
        mounted &&
        Epoch == _LockGeneration &&
        WidgetsBinding.instance.lifecycleState != AppLifecycleState.paused)
      setState(() {
        _Locked = false;
        _Issue = null;
      });
  }

  Future<String?> _Toggle() async {
    try {
      if (!await LocalAuthPlatform.instance.isDeviceSupported()) {
        return '当前手机未设置锁屏密码或生物识别，请先在系统设置中开启。';
      }
    } catch (_) {
      return '当前手机未设置锁屏密码或生物识别，请先在系统设置中开启。';
    }
    if (!await _Authenticate()) return '系统未确认身份，设置已保留。';
    final Next = !_Enabled;
    try {
      await _Store.Write('lock', Next ? 'on' : 'off');
      if (mounted) setState(() => _Enabled = Next);
      return null;
    } catch (_) {
      return '无法保存安全设置。';
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState State) {
    if (State == AppLifecycleState.paused && _Enabled && !_Locked) {
      ++_LockGeneration;
      if (mounted) setState(() => _Locked = true);
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  @override
  Widget build(BuildContext Context) {
    if (_Known && !_Locked)
      return MobileHome(LockedOnLeave: _Enabled, ToggleLock: _Toggle);
    return Scaffold(
      body: MobileContent(
        child: Center(
          child: ListView(
            padding: const EdgeInsets.all(24),
            shrinkWrap: true,
            children: [
              if (_Known)
                const Padding(
                  padding: EdgeInsets.all(24),
                  child: Icon(Icons.lock_outline, size: 42),
                ),
              if (_Issue != null) Text(_Issue!),
              if (_Known || _Issue != null)
                FilledButton(
                  onPressed: _Checking
                      ? null
                      : _Known
                      ? _Unlock
                      : _Load,
                  child: Text(_Known ? '解锁设备与会话' : '重试'),
                ),
              if (!_Known && _Issue == null) const CircularProgressIndicator(),
            ],
          ),
        ),
      ),
    );
  }
}
