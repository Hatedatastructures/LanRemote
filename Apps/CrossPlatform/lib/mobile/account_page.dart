import 'dart:convert';

import 'package:crypto/crypto.dart';
import 'package:flutter/services.dart';
import 'package:material_ui/material_ui.dart';

import 'coloros_icons.dart';
import 'coloros_style.dart';
import 'device_identity.dart';
import 'native_bridges.dart';

/// 与 Windows C++ `DeriveAccountLanSecret` 逐字节一致：
/// `SHA256("LanRemote-AccountSecret-v1|" + User + "|" + Password)` -> 32 字节。
List<int> DeriveAccountLanSecret(String User, String Password) {
  final Bytes = <int>[
    ...utf8.encode('LanRemote-AccountSecret-v1|'),
    ...utf8.encode(User),
    0x7c, // '|'
    ...utf8.encode(Password),
  ];
  return sha256.convert(Bytes).bytes;
}

/// 与 Windows C++ `DeriveAccountLanTag` 逐字节一致：
/// `SHA256("LanRemote-BeaconTag-v1|" + Secret)[0..16]` -> 32 位小写十六进制标签。
String DeriveAccountLanTag(List<int> Secret) {
  final Bytes = <int>[...utf8.encode('LanRemote-BeaconTag-v1|'), ...Secret];
  final Prefix = sha256.convert(Bytes).bytes.sublist(0, 16);
  return BytesToHex(Prefix);
}

String BytesToHex(List<int> Bytes) =>
    Bytes.map((B) => B.toRadixString(16).padLeft(2, '0')).join();

List<int>? HexToSecretBytes(String Hex) {
  final Clean = Hex.trim().toLowerCase();
  if (Clean.length != 64 || !RegExp(r'^[0-9a-f]{64}$').hasMatch(Clean)) {
    return null;
  }
  return [
    for (var I = 0; I < 64; I += 2)
      int.parse(Clean.substring(I, I + 2), radix: 16),
  ];
}

class AccountLanResult {
  const AccountLanResult({
    required this.Name,
    required this.SecretHex,
    required this.Tag,
  });

  final String Name;
  final String SecretHex;
  final String Tag;
}

final _ValidAccountUser = RegExp(r'^[a-z0-9._-]{3,64}$');

/// 账号与局域网标识二级页（与 Windows 同账号局域网鉴权协议逐字节一致）。
class AccountPage extends StatefulWidget {
  const AccountPage({
    super.key,
    required this.InitialName,
    this.InitialSecretHex = '',
    required this.PairedCount,
    this.Identity,
    this.Embedded = false,
    this.OnSaved,
  });

  final String InitialName;
  final String InitialSecretHex;
  final int PairedCount;
  final DeviceIdentity? Identity;
  final bool Embedded;
  final ValueChanged<AccountLanResult>? OnSaved;

  @override
  State<AccountPage> createState() => _AccountPageState();
}

class _AccountPageState extends State<AccountPage> {
  late final TextEditingController _Name = TextEditingController(
    text: widget.InitialName,
  );
  final TextEditingController _Password = TextEditingController();
  bool _Obscure = true;
  bool _Copied = false;
  String? _Error;

  String get _NormalizedUser => _Name.text.trim().toLowerCase();
  String get _PasswordText => _Password.text;

  List<int>? get _EffectiveSecret {
    if (_NormalizedUser.isEmpty) return null;
    if (_PasswordText.isNotEmpty) {
      return DeriveAccountLanSecret(_NormalizedUser, _PasswordText);
    }
    if (_NormalizedUser == widget.InitialName.trim().toLowerCase()) {
      return HexToSecretBytes(widget.InitialSecretHex);
    }
    return null;
  }

  String get _Tag {
    final Secret = _EffectiveSecret;
    return Secret == null ? '' : DeriveAccountLanTag(Secret);
  }

  bool get _Dirty =>
      _NormalizedUser != widget.InitialName.trim().toLowerCase() ||
      _PasswordText.isNotEmpty;

  @override
  void dispose() {
    _Name.dispose();
    _Password.dispose();
    super.dispose();
  }

  Future<void> _CopyTag() async {
    if (_Tag.isEmpty) return;
    await Clipboard.setData(ClipboardData(text: _Tag));
    HapticCue.Grab();
    if (!mounted) return;
    setState(() => _Copied = true);
    Future<void>.delayed(const Duration(seconds: 2), () {
      if (mounted) setState(() => _Copied = false);
    });
  }

  void _Clear() {
    HapticCue.ModifierLock();
    const Cleared = AccountLanResult(Name: '', SecretHex: '', Tag: '');
    if (widget.Embedded) {
      _Name.clear();
      _Password.clear();
      setState(() => _Error = null);
      widget.OnSaved?.call(Cleared);
      ScaffoldMessenger.maybeOf(context)?.showSnackBar(
        const SnackBar(
          content: Text('已清除本地账号标识'),
          behavior: SnackBarBehavior.floating,
        ),
      );
      return;
    }
    Navigator.pop(context, Cleared);
  }

  void _Save() {
    final User = _NormalizedUser;
    if (User.isEmpty) {
      _Clear();
      return;
    }
    if (!_ValidAccountUser.hasMatch(User)) {
      HapticCue.ErrorReject();
      setState(() => _Error = '账号需为 3–64 位小写字母、数字、点、下划线或连字符。');
      return;
    }
    List<int>? Secret;
    if (_PasswordText.isNotEmpty) {
      final PwBytes = utf8.encode(_PasswordText).length;
      if (PwBytes < 6 || PwBytes > 96) {
        HapticCue.ErrorReject();
        setState(() => _Error = '密码需为 6–96 个字节，请与电脑端保持一致。');
        return;
      }
      Secret = DeriveAccountLanSecret(User, _PasswordText);
    } else if (User == widget.InitialName.trim().toLowerCase()) {
      Secret = HexToSecretBytes(widget.InitialSecretHex);
    }
    if (Secret == null) {
      HapticCue.ErrorReject();
      setState(() => _Error = '请输入与电脑端相同的账号密码，以生成局域网直连密钥。');
      return;
    }
    HapticCue.Grab();
    final Result = AccountLanResult(
      Name: User,
      SecretHex: BytesToHex(Secret),
      Tag: DeriveAccountLanTag(Secret),
    );
    if (widget.Embedded) {
      _Password.clear();
      setState(() => _Error = null);
      widget.OnSaved?.call(Result);
      ScaffoldMessenger.maybeOf(context)?.showSnackBar(
        const SnackBar(
          content: Text('同账号局域网凭证已保存'),
          behavior: SnackBarBehavior.floating,
        ),
      );
      return;
    }
    Navigator.pop(context, Result);
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Green = ColorOsPalette.AccentMint(Dark);
    final Gray = ColorOsPalette.AccentGray(Dark);
    final Red = ColorOsPalette.AccentRed(Dark);
    final Hairline = ColorOsPalette.Hairline(Dark);
    final Active = _NormalizedUser.isNotEmpty;
    final Ready = _Tag.isNotEmpty;
    final InitialChar = Active
        ? _NormalizedUser.characters.first.toUpperCase()
        : '';

    final Content = ListView(
      padding: EdgeInsets.fromLTRB(
        widget.Embedded ? 0 : 16,
        widget.Embedded ? 18 : 12,
        widget.Embedded ? 0 : 16,
        32,
      ),
      children: [
        if (widget.Embedded) ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
            child: Text(
              '同账号直连',
              style: TextStyle(
                fontSize: 28,
                fontWeight: FontWeight.w700,
                color: ColorOsPalette.Ink(Dark),
                letterSpacing: -0.4,
              ),
            ),
          ),
        ],
        // 顶部居中头像与状态（Apple Account 经典视觉锚点）
        Column(
          children: [
            Container(
              width: 78,
              height: 78,
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                color: Ready ? Accent : ColorOsPalette.SurfaceSubtle(Dark),
              ),
              child: Center(
                child: Active
                    ? Text(
                        InitialChar,
                        style: TextStyle(
                          color: Ready
                              ? Colors.white
                              : ColorOsPalette.Ink(Dark),
                          fontSize: 32,
                          fontWeight: FontWeight.w700,
                        ),
                      )
                    : ColorOsIcon(
                        ColorOsGlyph.Account,
                        ColorValue: Gray,
                        Size: 36,
                      ),
              ),
            ),
            const SizedBox(height: 12),
            Text(
              Active ? _NormalizedUser : '未设置账号',
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: Theme.of(
                Context,
              ).textTheme.titleLarge?.copyWith(fontSize: 22),
            ),
            const SizedBox(height: 4),
            Text(
              Ready ? '同局域网免中继、免批准直连已就绪' : '与电脑端填写相同账号与密码即可离线直连',
              style: Theme.of(Context).textTheme.bodySmall,
            ),
          ],
        ),
        const SizedBox(height: 24),

        // 分组一：账号标识表单
        const ColorOsSectionTitle('局域网同账号凭证'),
        LuminousGlassCard(
          Padding: EdgeInsets.zero,
          Child: Column(
            children: [
              Padding(
                padding: const EdgeInsets.symmetric(
                  horizontal: 16,
                  vertical: 6,
                ),
                child: Row(
                  children: [
                    SizedBox(
                      width: 72,
                      child: Text(
                        '账号名称',
                        style: Theme.of(Context).textTheme.bodyLarge,
                      ),
                    ),
                    Expanded(
                      child: TextField(
                        controller: _Name,
                        autocorrect: false,
                        enableSuggestions: false,
                        textInputAction: TextInputAction.next,
                        onChanged: (_) => setState(() => _Error = null),
                        decoration: const InputDecoration(
                          filled: false,
                          border: InputBorder.none,
                          enabledBorder: InputBorder.none,
                          focusedBorder: InputBorder.none,
                          contentPadding: EdgeInsets.symmetric(vertical: 10),
                          hintText: '3–64 位小写字母、数字或 ._-',
                        ),
                      ),
                    ),
                    if (Active)
                      GestureDetector(
                        onTap: () => setState(() {
                          _Name.clear();
                          _Error = null;
                        }),
                        child: Padding(
                          padding: const EdgeInsets.all(4),
                          child: ColorOsIcon(
                            ColorOsGlyph.Close,
                            ColorValue: Gray,
                            Size: 16,
                          ),
                        ),
                      ),
                  ],
                ),
              ),
              Divider(height: 0.5, thickness: 0.5, indent: 16, color: Hairline),
              Padding(
                padding: const EdgeInsets.symmetric(
                  horizontal: 16,
                  vertical: 6,
                ),
                child: Row(
                  children: [
                    SizedBox(
                      width: 72,
                      child: Text(
                        '账号密码',
                        style: Theme.of(Context).textTheme.bodyLarge,
                      ),
                    ),
                    Expanded(
                      child: TextField(
                        controller: _Password,
                        obscureText: _Obscure,
                        autocorrect: false,
                        enableSuggestions: false,
                        textInputAction: TextInputAction.done,
                        onChanged: (_) => setState(() => _Error = null),
                        onSubmitted: (_) => _Save(),
                        decoration: InputDecoration(
                          filled: false,
                          border: InputBorder.none,
                          enabledBorder: InputBorder.none,
                          focusedBorder: InputBorder.none,
                          contentPadding: const EdgeInsets.symmetric(
                            vertical: 10,
                          ),
                          hintText:
                              widget.InitialSecretHex.isNotEmpty &&
                                  _NormalizedUser ==
                                      widget.InitialName.trim().toLowerCase()
                              ? '已保存密钥，留空保持不变'
                              : '与电脑端一致的 6–96 位密码',
                        ),
                      ),
                    ),
                    GestureDetector(
                      onTap: () => setState(() => _Obscure = !_Obscure),
                      child: Padding(
                        padding: const EdgeInsets.all(6),
                        child: Text(
                          _Obscure ? '显示' : '隐藏',
                          style: TextStyle(
                            color: Accent,
                            fontSize: 13,
                            fontWeight: FontWeight.w500,
                          ),
                        ),
                      ),
                    ),
                  ],
                ),
              ),
              if (Ready) ...[
                Divider(
                  height: 0.5,
                  thickness: 0.5,
                  indent: 16,
                  color: Hairline,
                ),
                Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 13,
                  ),
                  child: Row(
                    children: [
                      Text(
                        '局域网标签',
                        style: Theme.of(Context).textTheme.bodyLarge,
                      ),
                      const SizedBox(width: 12),
                      Expanded(
                        child: Text(
                          _Tag,
                          textAlign: TextAlign.right,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontFamily: 'monospace',
                            fontSize: 12.5,
                            color: ColorOsPalette.Muted(Dark),
                          ),
                        ),
                      ),
                      const SizedBox(width: 10),
                      GestureDetector(
                        onTap: _CopyTag,
                        child: Text(
                          _Copied ? '已复制' : '复制',
                          style: TextStyle(
                            color: _Copied ? Green : Accent,
                            fontSize: 13.5,
                            fontWeight: FontWeight.w600,
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
              ],
            ],
          ),
        ),
        if (_Error != null)
          Padding(
            padding: const EdgeInsets.fromLTRB(12, 0, 12, 10),
            child: Text(
              _Error!,
              style: TextStyle(
                color: Red,
                fontSize: 13,
                fontWeight: FontWeight.w500,
              ),
            ),
          ),
        Padding(
          padding: const EdgeInsets.fromLTRB(12, 0, 12, 18),
          child: Text(
            '仅在本地派生不可逆 SHA-256 密钥与局域网广播标签，与电脑端账号密码一致时自动发现并免批准直连。',
            style: Theme.of(Context).textTheme.bodySmall,
          ),
        ),

        // 分组二：当前生效能力
        const ColorOsSectionTitle('能力与设备'),
        LuminousGlassCard(
          Padding: EdgeInsets.zero,
          Child: Column(
            children: [
              _InfoRow(
                Label: '离线自动发现',
                Value: Ready ? '已开启' : '未启用',
                ValueColor: Ready ? Green : Gray,
              ),
              Divider(height: 0.5, thickness: 0.5, indent: 16, color: Hairline),
              _InfoRow(
                Label: '同账号免批准直连',
                Value: Ready ? '已开启' : '需手动同意',
                ValueColor: Ready ? Green : Gray,
              ),
              Divider(height: 0.5, thickness: 0.5, indent: 16, color: Hairline),
              _InfoRow(
                Label: '已配对电脑',
                Value: '${widget.PairedCount} 台',
                ValueColor: ColorOsPalette.Muted(Dark),
              ),
            ],
          ),
        ),
        const SizedBox(height: 16),

        FilledButton(onPressed: _Save, child: const Text('保存账号设置')),
        if (widget.InitialName.isNotEmpty) ...[
          const SizedBox(height: 10),
          LuminousGlassCard(
            OnTap: _Clear,
            Padding: const EdgeInsets.symmetric(vertical: 14),
            Child: Center(
              child: Text(
                '退出并清除本地账号标识',
                style: TextStyle(
                  color: Red,
                  fontSize: 15,
                  fontWeight: FontWeight.w600,
                ),
              ),
            ),
          ),
        ],
      ],
    );

    if (widget.Embedded) {
      return Align(
        alignment: Alignment.topCenter,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 540),
          child: Content,
        ),
      );
    }

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: const Text('账号'),
          actions: [
            if (_Dirty)
              Padding(
                padding: const EdgeInsets.only(right: 12),
                child: TextButton(
                  onPressed: _Save,
                  child: Text(
                    '完成',
                    style: TextStyle(
                      color: Accent,
                      fontSize: 16,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ),
              ),
          ],
        ),
        body: MobileContent(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: Content,
            ),
          ),
        ),
      ),
    );
  }
}

/// 本机设备证书指纹二级页（替换毛坯 AlertDialog，支持一键复制与分段核对）。
class FingerprintPage extends StatefulWidget {
  const FingerprintPage({
    super.key,
    required this.Identity,
    this.Embedded = false,
  });

  final DeviceIdentity Identity;
  final bool Embedded;

  @override
  State<FingerprintPage> createState() => _FingerprintPageState();
}

class _FingerprintPageState extends State<FingerprintPage> {
  bool _Copied = false;

  String get _Digest => widget.Identity.Fingerprint.toUpperCase();

  String get _Grouped {
    final Raw = _Digest;
    final Chunks = <String>[];
    for (var I = 0; I < Raw.length; I += 4) {
      Chunks.add(Raw.substring(I, I + 4 > Raw.length ? Raw.length : I + 4));
    }
    return Chunks.join('  ');
  }

  Future<void> _Copy() async {
    await Clipboard.setData(ClipboardData(text: _Digest));
    HapticCue.Grab();
    if (!mounted) return;
    setState(() => _Copied = true);
    Future<void>.delayed(const Duration(seconds: 2), () {
      if (mounted) setState(() => _Copied = false);
    });
  }

  @override
  Widget build(BuildContext Context) {
    final Dark = Theme.of(Context).brightness == Brightness.dark;
    final Accent = ColorOsPalette.Accent(Dark);
    final Green = ColorOsPalette.AccentMint(Dark);

    final Content = ListView(
      padding: EdgeInsets.fromLTRB(
        widget.Embedded ? 0 : 16,
        widget.Embedded ? 18 : 16,
        widget.Embedded ? 0 : 16,
        32,
      ),
      children: [
        if (widget.Embedded) ...[
          Padding(
            padding: const EdgeInsets.fromLTRB(4, 0, 4, 18),
            child: Text(
              '本机证书指纹',
              style: TextStyle(
                fontSize: 28,
                fontWeight: FontWeight.w700,
                color: ColorOsPalette.Ink(Dark),
                letterSpacing: -0.4,
              ),
            ),
          ),
        ],
        Column(
          children: [
            LuminousIconBadge(
              Glyph: ColorOsGlyph.Fingerprint,
              Tone: Accent,
              Size: 64,
              Circle: true,
            ),
            const SizedBox(height: 12),
            Text('端到端 TLS 设备身份', style: Theme.of(Context).textTheme.titleLarge),
            const SizedBox(height: 4),
            Text(
              '配对时与电脑端显示一致即代表链路未被篡改',
              style: Theme.of(Context).textTheme.bodySmall,
            ),
          ],
        ),
        const SizedBox(height: 24),
        const ColorOsSectionTitle('SHA-256 指纹'),
        LuminousGlassCard(
          Padding: const EdgeInsets.all(18),
          Child: SelectableText(
            _Grouped,
            textAlign: TextAlign.center,
            style: TextStyle(
              fontFamily: 'monospace',
              fontSize: 15,
              height: 1.7,
              letterSpacing: 0.6,
              fontWeight: FontWeight.w600,
              color: ColorOsPalette.Ink(Dark),
            ),
          ),
        ),
        const SizedBox(height: 8),
        FilledButton(
          onPressed: _Copy,
          style: _Copied
              ? FilledButton.styleFrom(backgroundColor: Green)
              : null,
          child: Text(_Copied ? '已复制到剪贴板' : '复制完整指纹'),
        ),
      ],
    );

    if (widget.Embedded) {
      return Align(
        alignment: Alignment.topCenter,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 540),
          child: Content,
        ),
      );
    }

    return ColorOsBackdrop(
      Child: Scaffold(
        backgroundColor: Colors.transparent,
        appBar: AppBar(
          leading: Padding(
            padding: const EdgeInsets.all(8),
            child: GlassCircleAction(
              Glyph: ColorOsGlyph.Back,
              TooltipText: '返回',
              OnPressed: () => Navigator.maybePop(Context),
            ),
          ),
          centerTitle: true,
          title: const Text('本机证书指纹'),
        ),
        body: MobileContent(
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 640),
              child: Content,
            ),
          ),
        ),
      ),
    );
  }
}

class _InfoRow extends StatelessWidget {
  const _InfoRow({
    required this.Label,
    required this.Value,
    required this.ValueColor,
  });

  final String Label;
  final String Value;
  final Color ValueColor;

  @override
  Widget build(BuildContext Context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
    child: Row(
      children: [
        Text(Label, style: Theme.of(Context).textTheme.bodyLarge),
        const Spacer(),
        Text(
          Value,
          style: TextStyle(
            fontSize: 14,
            color: ValueColor,
            fontWeight: FontWeight.w500,
          ),
        ),
      ],
    ),
  );
}
