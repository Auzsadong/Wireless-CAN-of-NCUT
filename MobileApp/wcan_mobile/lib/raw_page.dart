import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:share_plus/share_plus.dart';

import 'store.dart';
import 'theme.dart';

class RawPage extends StatefulWidget {
  final SignalStore store;
  const RawPage({super.key, required this.store});
  @override
  State<RawPage> createState() => _RawPageState();
}

class _RawPageState extends State<RawPage> {
  bool paused = false;
  String filter = '';
  List<CanFrame> snapshot = [];
  Timer? timer;

  @override
  void initState() {
    super.initState();
    refresh();
    timer = Timer.periodic(const Duration(milliseconds: 500), (_) {
      if (!paused && mounted) refresh();
    });
  }

  @override
  void dispose() {
    timer?.cancel();
    super.dispose();
  }

  void refresh() {
    if (paused) return;
    final text = filter.trim().toLowerCase();
    final frames = widget.store.rawFrames.reversed.where((f) {
      if (text.isEmpty) return true;
      return '${f.bus} ${f.idText} ${f.dataText}'.toLowerCase().contains(text);
    }).take(500).toList();
    setState(() => snapshot = frames);
  }

  Future<void> export() async {
    final buffer = StringBuffer('received_ms,bus,id,extended,dlc,data\n');
    for (final frame in widget.store.rawFrames) {
      buffer.writeln('${frame.receivedAt.millisecondsSinceEpoch},${frame.bus},${frame.idText},'
          '${frame.extended ? 1 : 0},${frame.dlc},${frame.dataText}');
    }
    await Share.share(buffer.toString());
  }

  @override
  Widget build(BuildContext context) {
    return Column(children: [
      Padding(
        padding: const EdgeInsets.fromLTRB(12, 8, 8, 4),
        child: Row(children: [
          Expanded(
            child: TextField(
              decoration: const InputDecoration(hintText: '筛选总线 / ID / 数据'),
              onChanged: (v) { filter = v; refresh(); },
            ),
          ),
          IconButton(onPressed: () { setState(() => paused = !paused); if (!paused) refresh(); },
              icon: Icon(paused ? Icons.play_arrow : Icons.pause)),
          IconButton(onPressed: export, icon: const Icon(Icons.ios_share)),
        ]),
      ),
      Padding(
        padding: const EdgeInsets.symmetric(horizontal: 12),
        child: Row(children: [
          Text('缓存 ${widget.store.rawFrames.length} / 2000', style: const TextStyle(color: WcanColors.muted, fontSize: 10)),
          const Spacer(),
          Text('显示最新 ${snapshot.length}', style: const TextStyle(color: WcanColors.muted, fontSize: 10)),
        ]),
      ),
      Expanded(
        child: ListView.separated(
          padding: const EdgeInsets.all(12),
          itemCount: snapshot.length,
          separatorBuilder: (_, __) => const Divider(height: 1),
          itemBuilder: (context, index) {
            final f = snapshot[index];
            return Padding(
              padding: const EdgeInsets.symmetric(vertical: 5),
              child: Row(children: [
                SizedBox(width: 42, child: Text(f.bus, style: const TextStyle(color: WcanColors.accent, fontSize: 11))),
                SizedBox(width: 82, child: Text(f.idText, style: const TextStyle(fontFamily: 'monospace', fontSize: 11))),
                Expanded(child: Text(f.dataText, style: const TextStyle(fontFamily: 'monospace', fontSize: 10, color: WcanColors.muted))),
                Text('${f.dlc}', style: const TextStyle(color: WcanColors.dim, fontSize: 9)),
              ]),
            );
          },
        ),
      ),
    ]);
  }
}
