import 'dart:async';
import 'dart:io';

import 'package:lanremote_workspace/mobile/udp_lan_discovery.dart';

/// 组件测试不能绑定发现端口或向真实网络发送广播。发现回放单独提供内存套接字。
Future<void> testExecutable(FutureOr<void> Function() Main) async {
  UdpLanDiscovery.Bind = (_) async => throw const SocketException('offline');
  UdpLanDiscovery.ListInterfaces = () async => const [];
  await Main();
}
