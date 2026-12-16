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

  /// 前台恢复、启动和手动刷新共享同一轮请求。手动刷新仍显示忙碌和错误状态。
  Future<void> _ProbeDevicesSilently() async {
    try {
      await _RefreshDirectory();
    } catch (_) {}
  }

  Future<void> _RefreshDirectory() {
    final Identity = _Identity;
    if (Identity == null || Identity.Certificate == 'fixture')
      return Future.value();
    return _Directory.Refresh(
      () => _Devices,
      Identity,
      _WithAccountSecret,
      () => _SetState(() {}),
    );
  }

  void _FetchMissing(PairedDevice Peer, DeviceIdentity Identity) {
    final Image = _Directory.NeedsThumbnail(Peer.Fingerprint);
    final Specs = _Directory.NeedsSpecs(Peer.Fingerprint);
    if (!Image && !Specs) return;
    final Armed = _WithAccountSecret(Peer);
    void Update(Object? Value) {
      if (Value != null) _SetState(() {});
    }

    if (Image)
      unawaited(_Directory.FetchThumbnail(Armed, Identity).then(Update));
    if (Specs)
      unawaited(_Directory.FetchHostSpecs(Armed, Identity).then(Update));
  }

  /// 前台每 3 秒更新在线状态。校验失败的设备不接受纯 TCP 探活结果。
  Future<void> _QuickStatusSweep() async {
    final Identity = _Identity;
    if (_SweepingStatus || !_AppForeground || _Devices.isEmpty) return;
    if (Identity?.Certificate == 'fixture') return;
    _SweepingStatus = true;
    try {
      // _Load 和 _Save 整体替换设备列表，列表未换时每个回调仍属于原设备。
      final Snapshot = _Devices;
      bool Present(PairedDevice Peer) =>
          identical(Snapshot, _Devices) || _Devices.contains(Peer);
      var AnyChanged = false;
      final NewlyOnline = <PairedDevice>[];
      await Future.wait(
        Snapshot.map((Peer) async {
          final Endpoint = Peer.LanEndpointKey;
          final ActiveBeacon = Endpoint.isEmpty
              ? null
              : _LatestLanHosts[Endpoint];
          // 若同 IP:Port 的局域网信标已是另一台设备/新证书，禁止纯 TCP 探活把旧记录反复置回「在线」导致列表狂闪
          if (ActiveBeacon != null &&
              ActiveBeacon.Fingerprint != Peer.Fingerprint) {
            if (_Directory.SetOnline(Peer.Fingerprint, false)) {
              AnyChanged = true;
            }
            return;
          }
          // 若 TLS 核验已明确返回身份不匹配或未授权，禁止纯 TCP 探活覆盖状态
          if (_Directory.HasVerifiedError(Peer.Fingerprint) ||
              _Directory.IsProbing(Peer.Fingerprint)) {
            return;
          }
          final WasOnline = _Directory.Status[Peer.Fingerprint] == '在线';
          // 纯中继或已通过中继在线的设备不参与局域网 TCP 判离线，避免每 3 秒被误刷离线
          if (!Peer.HasLan) {
            return;
          }
          final Reachable = await _Directory.QuickPingLan(Peer);
          if (!mounted ||
              !Present(Peer) ||
              _Directory.IsProbing(Peer.Fingerprint) ||
              (_Directory.Status[Peer.Fingerprint] == '在线') != WasOnline ||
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
      if (mounted && Identity != null) {
        for (final Peer in NewlyOnline) {
          if (Present(Peer)) _FetchMissing(Peer, Identity);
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
    final UpdatedList = DeviceIndex(_Devices);
    var ListDirty = false;

    for (final Host in Hosts) {
      final HostKey = '${Host.Address.trim().toLowerCase()}:${Host.Port}';
      var MatchedIdx = UpdatedList.ByFingerprint(Host.Fingerprint);
      if (MatchedIdx < 0 && HostKey.isNotEmpty) {
        // 同 IP:Port 主机重装/换证书后，若符合同账号或可信局域网免批准，直接就地更新指纹，杜绝重复卡片
        final SameLanIdx = UpdatedList.ByEndpoint(HostKey);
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
              !_Directory.Refreshing) {
            unawaited(_QuickStatusSweep());
          }
          continue;
        }
        if (Identity != null && Identity.Certificate != 'fixture') {
          _FetchMissing(Matched, Identity);
        }
      }
    }
    if (ListDirty) {
      unawaited(_Save(UpdatedList.ToList()));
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
    try {
      await _RefreshDirectory();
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
