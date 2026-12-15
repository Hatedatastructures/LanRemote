import 'package:material_ui/material_ui.dart';

/// Lucide 0.468.0 的工作区子集。图标名称与上游 font/info.json 一致。
abstract final class WorkspaceSymbols {
  static const _Family = 'WorkspaceLucide';
  static const Activity = IconData(0xe038, fontFamily: _Family);
  static const ArrowDownLeft = IconData(0xe047, fontFamily: _Family);
  static const ArrowLeft = IconData(0xe04c, fontFamily: _Family);
  static const ArrowRight = IconData(0xe04d, fontFamily: _Family);
  static const Check = IconData(0xe070, fontFamily: _Family);
  static const ChevronRight = IconData(0xe073, fontFamily: _Family);
  static const CircleAlert = IconData(0xe07b, fontFamily: _Family);
  static const CircleCheck = IconData(0xe225, fontFamily: _Family);
  static const Clipboard = IconData(0xe089, fontFamily: _Family);
  static const ClipboardPaste = IconData(0xe3eb, fontFamily: _Family);
  static const Copy = IconData(0xe0a2, fontFamily: _Family);
  static const Ellipsis = IconData(0xe0ba, fontFamily: _Family);
  static const EllipsisVertical = IconData(0xe0bb, fontFamily: _Family);
  static const Eye = IconData(0xe0be, fontFamily: _Family);
  static const EyeOff = IconData(0xe0bf, fontFamily: _Family);
  static const File = IconData(0xe0c4, fontFamily: _Family);
  static const FileDown = IconData(0xe31a, fontFamily: _Family);
  static const FileUp = IconData(0xe32a, fontFamily: _Family);
  static const Folder = IconData(0xe0dc, fontFamily: _Family);
  static const FolderOpen = IconData(0xe246, fontFamily: _Family);
  static const Gauge = IconData(0xe1be, fontFamily: _Family);
  static const Globe = IconData(0xe0eb, fontFamily: _Family);
  static const HandHeart = IconData(0xe5bd, fontFamily: _Family);
  static const Image = IconData(0xe0f9, fontFamily: _Family);
  static const Inbox = IconData(0xe0fa, fontFamily: _Family);
  static const Info = IconData(0xe0fe, fontFamily: _Family);
  static const KeyRound = IconData(0xe4a7, fontFamily: _Family);
  static const Laptop = IconData(0xe1cc, fontFamily: _Family);
  static const LaptopMinimal = IconData(0xe1d7, fontFamily: _Family);
  static const LayoutGrid = IconData(0xe104, fontFamily: _Family);
  static const LockKeyhole = IconData(0xe535, fontFamily: _Family);
  static const Minus = IconData(0xe11f, fontFamily: _Family);
  static const Monitor = IconData(0xe120, fontFamily: _Family);
  static const MonitorCog = IconData(0xe607, fontFamily: _Family);
  static const MonitorSmartphone = IconData(0xe3a5, fontFamily: _Family);
  static const Network = IconData(0xe128, fontFamily: _Family);
  static const Palette = IconData(0xe1dc, fontFamily: _Family);
  static const Pencil = IconData(0xe1f8, fontFamily: _Family);
  static const PictureInPicture2 = IconData(0xe3b2, fontFamily: _Family);
  static const Pin = IconData(0xe258, fontFamily: _Family);
  static const Plus = IconData(0xe140, fontFamily: _Family);
  static const Power = IconData(0xe143, fontFamily: _Family);
  static const QrCode = IconData(0xe1de, fontFamily: _Family);
  static const RefreshCw = IconData(0xe148, fontFamily: _Family);
  static const ScreenShare = IconData(0xe152, fontFamily: _Family);
  static const Search = IconData(0xe154, fontFamily: _Family);
  static const Send = IconData(0xe155, fontFamily: _Family);
  static const Settings = IconData(0xe157, fontFamily: _Family);
  static const ShieldCheck = IconData(0xe1fe, fontFamily: _Family);
  static const SlidersHorizontal = IconData(0xe299, fontFamily: _Family);
  static const Smartphone = IconData(0xe166, fontFamily: _Family);
  static const SquareTerminal = IconData(0xe209, fontFamily: _Family);
  static const Tablet = IconData(0xe181, fontFamily: _Family);
  static const Ticket = IconData(0xe20e, fontFamily: _Family);
  static const User = IconData(0xe19e, fontFamily: _Family);
  static const X = IconData(0xe1b1, fontFamily: _Family);
}

class WorkspaceIcon extends StatelessWidget {
  const WorkspaceIcon(
    this.IconValue, {
    super.key,
    this.SizeValue = 20,
    this.ColorValue,
  });

  final IconData IconValue;
  final double SizeValue;
  final Color? ColorValue;

  @override
  Widget build(BuildContext Context) =>
      Icon(IconValue, size: SizeValue, color: ColorValue);
}
