part of 'mobile_home.dart';

extension _HomeDeviceSync on _MobileHomeState {
  Future<void> _Add([String? Expected, String? InitialCode]) async {
    if (_Busy || _Identity == null) return;
    _SetState(() => _Busy = true);
    try {
      final Peer = await Navigator.push<PairedDevice>(
        context,
        ColorOsPageRoute(
          (_) => AddMobileDevice(
            _Identity!,
            ExpectedFingerprint: Expected,
            Relay: _Relay,
            InitialCode: InitialCode,
          ),
        ),
      );
      if (Peer != null && mounted) {
        await _Save([
          Peer.Merge(
            _Devices.where(
              (Other) => Other.Fingerprint == Peer.Fingerprint,
            ).firstOrNull,
          ),
          ..._Devices.where((Other) => Other.Fingerprint != Peer.Fingerprint),
        ]);
        unawaited(_ProbeDevicesSilently());
      }
    } catch (_) {
      _SetState(() => _Issue = '设备未保存，请检查安全存储并重新配对。');
    } finally {
      _SetState(() => _Busy = false);
    }
  }

  /// 一键直达大厂级动态贴合扫码页；扫到码后自动完成配对，也可在右上角切换手动输入。
  Future<void> _ScanAndAdd() async {
    if (_Busy || _Identity == null) return;
    final Result = await Navigator.push<QrScanResult>(
      context,
      ColorOsPageRoute((_) => const QrScannerPage(AllowManualSwitch: true)),
    );
    if (!mounted || Result == null) return;
    if (Result.SwitchToManual) {
      await _Add();
      return;
    }
    if (Result.Code != null) {
      await _Add(null, Result.Code);
    }
  }

  Future<void> _SelectLanHost(DiscoveredLanHost Host) async {
    final Existing = _Devices.where(
      (D) => D.Fingerprint == Host.Fingerprint,
    ).firstOrNull;
    if (Existing != null) {
      final Updated = PairedDevice(
        Host.Name.isNotEmpty ? Host.Name : Existing.Name,
        Host.Address,
        Host.Port,
        Existing.Fingerprint,
        Relay: Existing.Relay,
        HasLan: true,
        AccountLanSecret: _AccountSecret ?? Existing.AccountLanSecret,
      );
      if (Updated.Address != Existing.Address ||
          Updated.Port != Existing.Port ||
          !Existing.HasLan ||
          Updated.Name != Existing.Name) {
        await _Save([
          Updated,
          ..._Devices.where(
            (Other) => Other.Fingerprint != Updated.Fingerprint,
          ),
        ]);
      }
      _Open(Updated, '桌面');
      return;
    }
    if (Host.MatchesAccount(_AccountTag) && _AccountSecret != null) {
      HapticCue.Confirm();
      final Peer = PairedDevice(
        Host.Name,
        Host.Address,
        Host.Port,
        Host.Fingerprint,
        HasLan: true,
        AccountLanSecret: _AccountSecret,
      );
      await _Save([Peer, ..._Devices]);
      _Directory.SetOnline(Peer.Fingerprint, true);
      _Open(Peer, '桌面');
      return;
    }
    // 方案 2：主机显式开启了「信任当前局域网免批准直连」，无需账号与配对码直接连接，无需电脑端同意
    if (Host.TrustedLanDirect) {
      HapticCue.Confirm();
      final Peer = PairedDevice(
        Host.Name,
        Host.Address,
        Host.Port,
        Host.Fingerprint,
        HasLan: true,
      );
      await _Save([Peer, ..._Devices]);
      _Directory.SetOnline(Peer.Fingerprint, true);
      _Open(Peer, '桌面');
      return;
    }
    await _ShowLanConnectSheet(Host);
  }

  /// 启动及恢复前台后静默探测在线状态并拉取受控主机真实桌面缩略图（不打断界面操作）。
  Future<void> _ProbeDevicesSilently() async {
    final Identity = _Identity;
    if (_ProbingBackground || Identity == null || _Devices.isEmpty) return;
    if (Identity.Certificate == 'fixture') return;
    _ProbingBackground = true;
    final Seen = <String>{};
    try {
      for (var I = 0; I < _Devices.length; I += 3) {
        var BatchChanged = false;
        await Future.wait(
          _Devices.skip(I).take(3).map((Peer) async {
            final Armed = _WithAccountSecret(Peer);
            final BeforeStatus = _Directory.Status[Peer.Fingerprint];
            if (await _Directory.Probe(Armed, Identity)) {
              Seen.add(Peer.Fingerprint);
              final Results = await Future.wait<Object?>([
                _Directory.FetchThumbnail(Armed, Identity),
                _Directory.FetchHostSpecs(Armed, Identity),
              ]);
              if (Results[0] != null || Results[1] != null) {
                BatchChanged = true;
              }
            }
            if (_Directory.Status[Peer.Fingerprint] != BeforeStatus) {
              BatchChanged = true;
            }
          }),
        );
        if (!mounted) return;
        if (BatchChanged) _SetState(() {});
      }
      if (mounted && Seen.isNotEmpty)
        await _Directory.Save({
          ..._Directory.Labels,
          for (final Peer in _Devices)
            if (Seen.contains(Peer.Fingerprint))
              Peer.Fingerprint: _Directory.For(Peer).SeenNow(),
        });
    } catch (_) {
    } finally {
      _ProbingBackground = false;
    }
  }

  /// 前台每 3 秒轻量 TCP 探活，毫秒级同步所有已配对电脑的真实在线/离线状态（彻底解决状态滞后与不更新）。
  Future<void> _QuickStatusSweep() async {
    final Identity = _Identity;
    if (_SweepingStatus || !_AppForeground || _Devices.isEmpty) return;
    if (Identity?.Certificate == 'fixture') return;
    _SweepingStatus = true;
    try {
      final Snapshot = List<PairedDevice>.of(_Devices);
      var AnyChanged = false;
      final NewlyOnline = <PairedDevice>[];
      await Future.wait(
        Snapshot.map((Peer) async {
          final ActiveBeacon = Peer.LanEndpointKey.isEmpty
              ? null
              : _LatestLanHosts[Peer.LanEndpointKey];
          // 若同 IP:Port 的局域网信标已是另一台设备/新证书，禁止纯 TCP 探活把旧记录反复置回「在线」导致列表狂闪
          if (ActiveBeacon != null &&
              ActiveBeacon.Fingerprint != Peer.Fingerprint) {
            if (_Directory.SetOnline(Peer.Fingerprint, false)) {
              AnyChanged = true;
            }
            return;
          }
          // 若 TLS 核验已明确返回身份不匹配或未授权，禁止纯 TCP 探活覆盖状态
          if (_Directory.HasVerifiedError(Peer.Fingerprint)) {
            return;
          }
          final WasOnline = _Directory.Status[Peer.Fingerprint] == '在线';
          // 纯中继或已通过中继在线的设备不参与局域网 TCP 判离线，避免每 3 秒被误刷离线
          if (!Peer.HasLan) {
            return;
          }
          final Reachable = await _Directory.QuickPingLan(Peer);
          if (!mounted ||
              !_Devices.contains(Peer) ||
              _Directory.HasVerifiedError(Peer.Fingerprint))
            return;
          if (!Reachable && Peer.Relay != null && WasOnline) {
            return;
          }
          if (Reachable && !WasOnline && Identity != null) {
            if (await _Directory.Probe(_WithAccountSecret(Peer), Identity))
              NewlyOnline.add(Peer);
            AnyChanged = true;
            return;
          }
          if (_Directory.SetOnline(Peer.Fingerprint, Reachable)) {
            AnyChanged = true;
            if (Reachable) NewlyOnline.add(Peer);
          }
        }),
      );
      if (AnyChanged) {
        _SetState(() {});
      }
      if (Identity != null && NewlyOnline.isNotEmpty) {
        for (final Peer in NewlyOnline) {
          final Armed = _WithAccountSecret(Peer);
          if (!_Directory.Thumbnails.containsKey(Peer.Fingerprint)) {
            unawaited(
              _Directory.FetchThumbnail(Armed, Identity).then((Bytes) {
                if (Bytes != null) _SetState(() {});
              }),
            );
          }
          if (!_Directory.HostSpecs.containsKey(Peer.Fingerprint)) {
            unawaited(
              _Directory.FetchHostSpecs(Armed, Identity).then((Specs) {
                if (Specs != null) _SetState(() {});
              }),
            );
          }
        }
      }
    } catch (_) {
    } finally {
      _SweepingStatus = false;
    }
  }

  void _OnLanHostsChanged(List<DiscoveredLanHost> Hosts) {
    if (!mounted || _Busy) return;
    _LatestLanHosts
      ..clear()
      ..addEntries(
        Hosts.where((H) => H.Address.isNotEmpty && H.Port > 0).map(
          (H) => MapEntry('${H.Address.trim().toLowerCase()}:${H.Port}', H),
        ),
      );
    var Changed = false;
    final Identity = _Identity;
    final CurrentSet = <String>{for (final H in Hosts) H.Fingerprint};
    final Disappeared = _LastLanFingerprints.difference(CurrentSet);
    _LastLanFingerprints = CurrentSet;
    var UpdatedList = List<PairedDevice>.of(_Devices);
    var ListDirty = false;

    for (final Host in Hosts) {
      final HostKey = '${Host.Address.trim().toLowerCase()}:${Host.Port}';
      var MatchedIdx = UpdatedList.indexWhere(
        (D) => D.Fingerprint == Host.Fingerprint,
      );
      if (MatchedIdx < 0 && HostKey.isNotEmpty) {
        // 同 IP:Port 主机重装/换证书后，若符合同账号或可信局域网免批准，直接就地更新指纹，杜绝重复卡片
        final SameLanIdx = UpdatedList.indexWhere(
          (D) => D.LanEndpointKey == HostKey,
        );
        if (SameLanIdx >= 0 &&
            (Host.TrustedLanDirect ||
                (Host.MatchesAccount(_AccountTag) && _AccountSecret != null))) {
          final Old = UpdatedList[SameLanIdx];
          UpdatedList[SameLanIdx] = PairedDevice(
            Host.Name.isNotEmpty ? Host.Name : Old.Name,
            Host.Address,
            Host.Port,
            Host.Fingerprint,
            Relay: Old.Relay,
            HasLan: true,
            AccountLanSecret: _AccountSecret ?? Old.AccountLanSecret,
          );
          _Directory.SetOnline(Old.Fingerprint, false);
          MatchedIdx = SameLanIdx;
          ListDirty = true;
          Changed = true;
        } else if (SameLanIdx >= 0) {
          // 同 IP:Port 上已是不同指纹且未免批准，将旧记录标记为离线避免假在线
          if (_Directory.SetOnline(
            UpdatedList[SameLanIdx].Fingerprint,
            false,
          )) {
            Changed = true;
          }
        }
      }
      if (MatchedIdx >= 0) {
        var Matched = UpdatedList[MatchedIdx];
        if (Matched.Address != Host.Address ||
            Matched.Port != Host.Port ||
            !Matched.HasLan ||
            (Host.Name.isNotEmpty && Matched.Name != Host.Name)) {
          Matched = PairedDevice(
            Host.Name.isNotEmpty ? Host.Name : Matched.Name,
            Host.Address,
            Host.Port,
            Matched.Fingerprint,
            Relay: Matched.Relay,
            HasLan: true,
            AccountLanSecret: Matched.AccountLanSecret,
          );
          UpdatedList[MatchedIdx] = Matched;
          ListDirty = true;
        }
        if (_Directory.Status[Matched.Fingerprint] != '在线') {
          if (!_Directory.HasVerifiedError(Matched.Fingerprint) &&
              !_ProbingBackground) {
            unawaited(_QuickStatusSweep());
          }
          continue;
        }
        if (Identity != null && Identity.Certificate != 'fixture') {
          final LivePeer = _WithAccountSecret(Matched);
          if (!_Directory.Thumbnails.containsKey(Matched.Fingerprint)) {
            unawaited(
              _Directory.FetchThumbnail(LivePeer, Identity).then((Bytes) {
                if (Bytes != null) _SetState(() {});
              }),
            );
          }
          if (!_Directory.HostSpecs.containsKey(Matched.Fingerprint)) {
            unawaited(
              _Directory.FetchHostSpecs(LivePeer, Identity).then((Specs) {
                if (Specs != null) _SetState(() {});
              }),
            );
          }
        }
      }
    }
    if (ListDirty) {
      unawaited(_Save(UpdatedList));
    } else if (Changed) {
      _SetState(() {});
    }
    // 有已配对主机从局域网信标消失时立刻发起一次极速 TCP 探活，瞬间切换为离线态
    if (Disappeared.isNotEmpty) {
      unawaited(_QuickStatusSweep());
    }
  }

  Future<void> _Refresh() async {
    if (_Busy || _Identity == null) return;
    _SetState(() => _Busy = true);
    final Seen = <String>{};
    try {
      for (var I = 0; I < _Devices.length; I += 3) {
        await Future.wait(
          _Devices.skip(I).take(3).map((Peer) async {
            final Armed = _WithAccountSecret(Peer);
            if (await _Directory.Probe(Armed, _Identity!)) {
              Seen.add(Peer.Fingerprint);
              await Future.wait([
                _Directory.FetchThumbnail(Armed, _Identity!),
                _Directory.FetchHostSpecs(Armed, _Identity!),
              ]);
            }
          }),
        );
        if (!mounted) return;
        _SetState(() {});
      }
      if (mounted && Seen.isNotEmpty)
        await _Directory.Save({
          ..._Directory.Labels,
          for (final Peer in _Devices)
            if (Seen.contains(Peer.Fingerprint))
              Peer.Fingerprint: _Directory.For(Peer).SeenNow(),
        });
    } catch (_) {
      _SetState(() => _Issue = '无法刷新设备状态。');
    } finally {
      _SetState(() => _Busy = false);
    }
  }

  Future<DeviceLabels?> _Labels(PairedDevice Peer) async {
    if (_Busy) return null;
    _SetState(() => _Busy = true);
    try {
      final Value = await EditDeviceLabels(context, Peer, _Directory.For(Peer));
      if (Value != null && mounted) {
        await _Directory.Save({..._Directory.Labels, Peer.Fingerprint: Value});
        _SetState(() {});
        return Value;
      }
      return null;
    } catch (_) {
      _SetState(() => _Issue = '设备分组未保存。');
      return null;
    } finally {
      _SetState(() => _Busy = false);
    }
  }

  Future<void> _WakeHost(PairedDevice Peer) async {
    final Mac = _Directory.For(Peer).MacAddress;
    if (Mac.isEmpty) {
      _SetState(() => _Issue = '${Peer.Name} 尚未登记 MAC 地址，请在「编辑分组与 MAC」中补充。');
      return;
    }
    final Sent = await WakeOnLanSender.Send(Mac);
    if (!mounted) return;
    _SetState(
      () => _Issue = Sent
          ? '已向 ${Peer.Name} ($Mac) 发送局域网唤醒包。'
          : '唤醒包发送失败，请核对局域网与 MAC 格式。',
    );
  }
}
