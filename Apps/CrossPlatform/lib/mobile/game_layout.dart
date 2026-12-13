import 'dart:convert';
import 'package:material_ui/material_ui.dart';

import 'device_identity.dart';

const GameKeys = {'空格':57,'E':18,'R':19,'Shift':42,'F':33};
class GameLayout {
  GameLayout(this.Name,{this.KeyName='空格',this.Scale=1,this.Opacity=0.48,this.Sensitivity=2,Map<String,dynamic>? Positions})
      : Positions=Positions??{};
  String Name,KeyName;
  double Scale,Opacity,Sensitivity;
  Map<String,dynamic> Positions;
  Map<String,Object> ToJson()=>{'name':Name,'keyName':KeyName,'scan':GameKeys[KeyName]??57,'scale':Scale,
    'opacity':Opacity,'sensitivity':Sensitivity,'positions':Positions};
  factory GameLayout.FromJson(Map Value)=>GameLayout(Value['name'] as String,
    KeyName:Value['keyName'] as String,Scale:(Value['scale'] as num).toDouble().clamp(.6,1.6),
    Opacity:(Value['opacity'] as num).toDouble().clamp(.2,.9),
    Sensitivity:(Value['sensitivity'] as num).toDouble().clamp(.5,5),
    Positions:Map<String,dynamic>.from(Value['positions'] as Map));
  Future<void> Save(String Peer)=>MobileStore().UpdateMap('games',(All){
    final Profiles=Map<String,dynamic>.from(All[Peer] as Map? ?? {});
    Profiles[Name]=ToJson();All[Peer]=Profiles;
  });
}

Future<GameLayout?> PickGameLayout(BuildContext Context,String Peer)async{
  final TextValue=await MobileStore().Read('games');
  final All=TextValue==null ? {} : jsonDecode(TextValue) as Map;
  final Profiles=Map<String,dynamic>.from(All[Peer] as Map? ?? {});
  if(!Context.mounted)return null;
  return showDialog<GameLayout>(context:Context,builder:(_)=>_GameEditor(Profiles));
}

class _GameEditor extends StatefulWidget{
  const _GameEditor(this.Profiles);
  final Map<String,dynamic> Profiles;
  @override
  State<_GameEditor> createState()=>_GameEditorState();
}
class _GameEditorState extends State<_GameEditor>{
  late GameLayout _Value=widget.Profiles.isEmpty ? GameLayout('默认') :
    GameLayout.FromJson(widget.Profiles.values.first as Map);
  int _Revision=0;

  void _ApplyPreset(String Name, String KeyName, double Scale, double Sensitivity) {
    setState(() {
      _Value = GameLayout(
        Name,
        KeyName: KeyName,
        Scale: Scale,
        Opacity: 0.45,
        Sensitivity: Sensitivity,
      );
      _Revision++;
    });
  }

  @override
  Widget build(BuildContext Context)=>AlertDialog(title:const Text('游戏键位'),content:SingleChildScrollView(
    child:Column(mainAxisSize:MainAxisSize.min,crossAxisAlignment:CrossAxisAlignment.stretch,children:[
      Wrap(spacing:6,runSpacing:6,children:[
        ActionChip(label:const Text('FPS 射击'),onPressed:()=>_ApplyPreset('FPS 射击','R',1.0,2.8)),
        ActionChip(label:const Text('MOBA 竞技'),onPressed:()=>_ApplyPreset('MOBA 竞技','空格',1.05,1.8)),
        ActionChip(label:const Text('3A 动作'),onPressed:()=>_ApplyPreset('3A 动作','E',1.1,2.2)),
        ActionChip(label:const Text('通用键鼠'),onPressed:()=>_ApplyPreset('通用键鼠','Shift',0.95,1.6)),
      ]),
      const SizedBox(height:8),
      if(widget.Profiles.isNotEmpty) DropdownButton<String>(isExpanded:true,hint:const Text('载入配置'),
        items:[for(final Key in widget.Profiles.keys)DropdownMenuItem(value:Key,child:Text(Key))],
        onChanged:(V){if(V!=null)setState((){_Value=GameLayout.FromJson(widget.Profiles[V] as Map);_Revision++;});}),
      TextFormField(key:ValueKey(_Revision),initialValue:_Value.Name,maxLength:64,decoration:const InputDecoration(labelText:'游戏或配置名'),
        onChanged:(V)=>setState(()=>_Value.Name=V.trim())),
      DropdownButton<String>(isExpanded:true,value:_Value.KeyName,
        items:[for(final K in GameKeys.keys)DropdownMenuItem(value:K,child:Text('动作键 · $K'))],
        onChanged:(V){if(V!=null)setState(()=>_Value.KeyName=V);}),
      const Text('键位大小'),Slider(value:_Value.Scale,min:.6,max:1.6,onChanged:(V)=>setState(()=>_Value.Scale=V)),
      const Text('不透明度'),Slider(value:_Value.Opacity,min:.2,max:.9,onChanged:(V)=>setState(()=>_Value.Opacity=V)),
      const Text('视角灵敏度'),Slider(value:_Value.Sensitivity,min:.5,max:5,onChanged:(V)=>setState(()=>_Value.Sensitivity=V)),
    ])),actions:[TextButton(onPressed:()=>Navigator.pop(Context),child:const Text('取消')),
      FilledButton(onPressed:_Value.Name.isEmpty ? null : ()=>Navigator.pop(Context,_Value),child:const Text('使用键位'))]);
}
