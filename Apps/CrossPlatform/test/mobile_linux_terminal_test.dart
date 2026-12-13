import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:lanremote_workspace/mobile/device_identity.dart';
import 'package:lanremote_workspace/mobile/mobile_pairing.dart';
import 'package:lanremote_workspace/mobile/terminal_client.dart';

void main() {
  final Program = Platform.environment['LR_LINUX_TERMINAL_HOST'];
  test('same mobile client pairs with POSIX PTY, changes size and reattaches', () async {
    final Distro=Platform.environment['LR_TEST_WSL_DISTRO'];
    final Args=[Program!, '127.0.0.1','--ephemeral','--ports','0','0'];
    final Host=await Process.start(Distro==null?Program:'wsl.exe',Distro==null?Args.sublist(1):['-d',Distro,'--',...Args]);
    final Code=Completer<String>();
    final Stdout=Host.stdout.transform(utf8.decoder).transform(const LineSplitter()).listen((Line){
      if(Line.startsWith('READY ')) Host.stdin.writeln('pair');
      if(Line.startsWith('PAIR ') && !Code.isCompleted) Code.complete(Line.substring(5));
      if(Line.startsWith('REQUEST ')) {
        final Fields=Line.split(' ');
        if(['pair','terminal'].contains(Fields[2]))Host.stdin.writeln('allow ${Fields[1]}');
      }
    });
    unawaited(Host.stderr.drain<void>());
    try{
      final Identity=DeviceIdentity.Generate();
      final Pair=LanPairCode.Parse(await Code.future.timeout(const Duration(seconds:15)));
      final Peer=await MobilePairing().Pair(Pair,Identity,(_){});
      TerminalBookmark? Saved;
      final First=TerminalClient(Peer,Identity);
      var TextValue='';
      try {
        await First.Run(Directory:'/tmp',Opened:(Item)async{Saved=Item;},Status:(_){
          if(First.Ready)First.Input(r"""N=574; printf 'FIRST-%s-%s\n' "$N" "$$" """+'\r');
        },Output:(Bytes,Gap)async{
          TextValue+=latin1.decode(Bytes);
          if(TextValue.contains('FIRST-574-${Saved!.Pid}'))First.Detach();
        }).timeout(const Duration(seconds:12));
      }finally{First.Detach();}
      await Future<void>.delayed(const Duration(milliseconds:200));
      final Next=TerminalClient(Peer,Identity)..Resize(101,31);
      var Output='';
      try{
        final Ended=await Next.Run(Resume:Saved,Opened:(Item)async{expect(Item.Pid,Saved!.Pid);},Status:(_){
          if(Next.Ready)Next.Input(r"""printf 'CWD=%s, n=%s, pid=%s\n' "$PWD" "$N" "$$"; stty size"""+'\r');
        },Output:(Bytes,Gap)async{
          Output+=latin1.decode(Bytes);
          if(Output.contains('CWD=/tmp, n=574, pid=${Saved!.Pid}') && Output.contains('31 101'))Next.End();
        }).timeout(const Duration(seconds:12));
        expect(Ended,isTrue);
      }finally{Next.Detach();}
    }finally{
      Host.stdin.writeln('quit');
      await Host.stdin.close();
      await Host.exitCode.timeout(const Duration(seconds:5),onTimeout:(){Host.kill();return -1;});
      await Stdout.cancel();
    }
  },skip:Program==null?'Set LR_LINUX_TERMINAL_HOST to a non-root Linux host executable.':false);
}
