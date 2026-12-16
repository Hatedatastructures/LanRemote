import 'dart:convert';
import 'dart:io';
import 'dart:isolate';
import 'dart:math';

import 'package:basic_utils/basic_utils.dart';
import 'package:crypto/crypto.dart';
import 'package:flutter/services.dart';

class MobileStore {
  static const _Channel = MethodChannel('lanremote/mobile_store');
  static final _Changes = <String, Future<void>>{};

  Future<String?> Read(String Key) =>
      _Channel.invokeMethod<String>('read', {'key': Key});

  /// 新页面重新加载缓存时，先等此前排队的同名写入完成。写入失败时读取上一次持久化值。
  Future<String?> ReadAfterWrites(String Key) {
    final Pending = _Changes[Key];
    if (Pending == null) return Read(Key);
    return Pending.catchError((Object _) {}).then((_) => Read(Key));
  }

  Future<void> Write(String Key, String Value) =>
      WriteCurrent(Key, () => Value);

  /// 同名写入轮到执行时才生成正文。构建过程不能等候同一队列。
  Future<void> WriteCurrent(String Key, String Function() Value) =>
      _Serialize(Key, () => _Write(Key, Value()));

  Future<void> _Write(String Key, String Value) =>
      _Channel.invokeMethod<void>('write', {'key': Key, 'value': Value});

  Future<void> UpdateMap(
    String Key,
    void Function(Map<String, dynamic>) Apply,
  ) => _Serialize(Key, () async {
    final Value = await Read(Key);
    final Fields = Value == null
        ? <String, dynamic>{}
        : jsonDecode(Value) as Map<String, dynamic>;
    Apply(Fields);
    await _Write(Key, jsonEncode(Fields));
  });

  Future<void> _Serialize(String Key, Future<void> Function() Action) async {
    final Before = _Changes[Key] ?? Future<void>.value();
    final Next = Before.catchError((Object _) {}).then((_) => Action());
    _Changes[Key] = Next;
    try {
      await Next;
    } finally {
      if (identical(_Changes[Key], Next)) _Changes.remove(Key);
    }
  }
}

class DeviceIdentity {
  DeviceIdentity(this.Certificate, this.Key);
  final String Certificate;
  final String Key;

  static DeviceIdentity Generate() {
    final Keys = CryptoUtils.generateEcKeyPair();
    final Private = Keys.privateKey as ECPrivateKey;
    final Request = X509Utils.generateEccCsrPem(
      {'CN': 'LanRemote Mobile'},
      Private,
      Keys.publicKey as ECPublicKey,
    );
    final Certificate = X509Utils.generateSelfSignedCertificate(
      Private,
      Request,
      3650,
      notBefore: DateTime.now().toUtc().subtract(const Duration(minutes: 1)),
    );
    return DeviceIdentity(
      Certificate,
      CryptoUtils.encodeEcPrivateKeyToPem(Private),
    );
  }

  late final SecurityContext _Context = _CreateContext();
  SecurityContext Context() => _Context;

  /// 客户端 X.509 证书的 DER SHA-256 指纹（与 C++ `X509_digest(..., EVP_sha256())` 逐字节一致）。
  late final String Fingerprint = _ComputeFingerprint();

  String _ComputeFingerprint() {
    final Lines = Certificate.split(
      RegExp(r'\r?\n'),
    ).where((Line) => Line.isNotEmpty && !Line.startsWith('-----')).join();
    try {
      return sha256.convert(base64.decode(Lines)).toString().toLowerCase();
    } on FormatException {
      return sha256.convert(utf8.encode(Certificate)).toString().toLowerCase();
    }
  }

  SecurityContext _CreateContext() {
    final Context = SecurityContext(withTrustedRoots: false)
      ..minimumTlsProtocolVersion = TlsProtocolVersion.tls1_3;
    if (Platform.isIOS) {
      final RandomValue = Random.secure();
      final Password = base64.encode(
        List.generate(24, (_) => RandomValue.nextInt(256)),
      );
      final Pfx = Pkcs12Utils.generatePkcs12(
        Key,
        [Certificate],
        password: Password,
        certPbe: 'PBE-SHA1-3DES',
      );
      Context.usePrivateKeyBytes(Pfx, password: Password);
    } else {
      Context.useCertificateChainBytes(utf8.encode(Certificate));
      Context.usePrivateKeyBytes(utf8.encode(Key));
    }
    return Context;
  }

  static Future<DeviceIdentity> Load(MobileStore Store) async {
    final Saved = await Store.Read('identity');
    if (Saved != null) {
      final Fields = jsonDecode(Saved) as Map<String, dynamic>;
      return DeviceIdentity(
        Fields['certificate'] as String,
        Fields['key'] as String,
      );
    }
    final NewIdentity = await Isolate.run(Generate);
    await Store.Write(
      'identity',
      jsonEncode({
        'certificate': NewIdentity.Certificate,
        'key': NewIdentity.Key,
      }),
    );
    return NewIdentity;
  }
}
