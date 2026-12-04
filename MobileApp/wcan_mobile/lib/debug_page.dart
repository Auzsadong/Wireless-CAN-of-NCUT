import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:share_plus/share_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import 'board_api.dart';
import 'store.dart';
import 'theme.dart';

class DebugPage extends StatelessWidget {
  final SignalStore store;
  final BoardApi api;

  const DebugPage({super.key, required this.store, required this.api});

  @override
  Widget build(BuildContext context) {
    return DefaultTabController(
      length: 4,
      child: Column(children: [
        Container(
          color: WcanColors.panel,
          child: const TabBar(
            isScrollable: true,
            tabAlignment: TabAlignment.start,
            indicatorColor: WcanColors.accent,
            labelColor: WcanColors.accent,
            unselectedLabelColor: WcanColors.muted,
            tabs: [
              Tab(text: '报文监视'),
              Tab(text: 'CAN 收发'),
              Tab(text: 'SD 管理'),
              Tab(text: '设备 / RTC / Wi-Fi'),
            ],
          ),
        ),
        Expanded(
          child: TabBarView(children: [
            _MonitorTab(store: store),
            _CanTxTab(api: api),
            _SdManageTab(api: api),
            _DeviceTab(api: api),
          ]),
        ),
      ]),
    );
  }
}

// ============================================================================
// 1. 报文监视 (实时流 + ID 汇总 + 单 ID 监视 + CSV 分享)
// ============================================================================
class _MonitorTab extends StatefulWidget {
  final SignalStore store;
  const _MonitorTab({required this.store});

  @override
  State<_MonitorTab> createState() => _MonitorTabState();
}

class _MonitorTabState extends State<_MonitorTab> {
  bool paused = false;
  bool idSummaryMode = false;
  String filter = '';
  List<CanFrame> snapshot = [];
  Timer? timer;

  @override
  void initState() {
    super.initState();
    _refresh();
    timer = Timer.periodic(const Duration(milliseconds: 400), (_) {
      if (!paused && mounted) _refresh();
    });
  }

  @override
  void dispose() {
    timer?.cancel();
    super.dispose();
  }

  void _refresh() {
    if (paused) return;
    final text = filter.trim().toLowerCase();
    final frames = widget.store.rawFrames.reversed.where((f) {
      if (text.isEmpty) return true;
      return '${f.bus} CH${f.channel} ${f.idText} ${f.dataText}'.toLowerCase().contains(text);
    }).take(500).toList();
    setState(() => snapshot = frames);
  }

  Future<void> _exportCsv() async {
    final buffer = StringBuffer('received_ms,channel,bus,id,extended,dlc,data\n');
    for (final frame in widget.store.rawFrames) {
      buffer.writeln(
          '${frame.receivedAt.millisecondsSinceEpoch},${frame.channel},${frame.bus},${frame.idText},'
          '${frame.extended ? 1 : 0},${frame.dlc},${frame.dataText}');
    }
    await Share.share(buffer.toString());
  }

  void _openSingleId(int channel, int canId, String idText, String bus) {
    showModalBottomSheet<void>(
      context: context,
      isScrollControlled: true,
      backgroundColor: WcanColors.panel,
      builder: (_) => _SingleIdSheet(
        store: widget.store,
        channel: channel,
        canId: canId,
        idText: idText,
        bus: bus,
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final Map<String, _IdSummary> summaryMap = {};
    if (idSummaryMode) {
      final text = filter.trim().toLowerCase();
      for (final f in widget.store.rawFrames) {
        if (text.isNotEmpty &&
            !'${f.bus} CH${f.channel} ${f.idText} ${f.dataText}'.toLowerCase().contains(text)) {
          continue;
        }
        final key = '${f.channel}:${f.canId}:${f.extended}';
        final existing = summaryMap[key];
        if (existing == null) {
          summaryMap[key] = _IdSummary(f, 1);
        } else {
          existing.count++;
          existing.latest = f;
        }
      }
    }
    final summaryList = summaryMap.values.toList()
      ..sort((a, b) => a.latest.canId.compareTo(b.latest.canId));

    return Column(children: [
      Padding(
        padding: const EdgeInsets.fromLTRB(12, 8, 8, 4),
        child: Row(children: [
          Expanded(
            child: TextField(
              decoration: const InputDecoration(hintText: '筛选总线 / 通道 / ID / 数据', isDense: true),
              onChanged: (v) {
                filter = v;
                _refresh();
              },
            ),
          ),
          IconButton(
            tooltip: idSummaryMode ? '切换到实时流' : '切换到 ID 汇总',
            onPressed: () => setState(() => idSummaryMode = !idSummaryMode),
            icon: Icon(idSummaryMode ? Icons.view_list : Icons.table_rows,
                color: idSummaryMode ? WcanColors.accent : null),
          ),
          IconButton(
            tooltip: paused ? '继续' : '暂停',
            onPressed: () {
              setState(() => paused = !paused);
              if (!paused) _refresh();
            },
            icon: Icon(paused ? Icons.play_arrow : Icons.pause),
          ),
          IconButton(tooltip: '导出 CSV', onPressed: _exportCsv, icon: const Icon(Icons.ios_share)),
        ]),
      ),
      Padding(
        padding: const EdgeInsets.symmetric(horizontal: 12),
        child: Row(children: [
          Text('缓存 ${widget.store.rawFrames.length} / 2000 · 总帧 ${widget.store.totalFrames}',
              style: const TextStyle(color: WcanColors.muted, fontSize: 10)),
          const Spacer(),
          Text(idSummaryMode ? 'ID 数 ${summaryList.length} (点击看单 ID)' : '显示最新 ${snapshot.length} (点击看单 ID)',
              style: const TextStyle(color: WcanColors.muted, fontSize: 10)),
        ]),
      ),
      Expanded(
        child: idSummaryMode
            ? ListView.separated(
                padding: const EdgeInsets.all(12),
                itemCount: summaryList.length,
                separatorBuilder: (_, __) => const Divider(height: 1),
                itemBuilder: (context, index) {
                  final s = summaryList[index];
                  final f = s.latest;
                  return InkWell(
                    onTap: () => _openSingleId(f.channel, f.canId, f.idText, f.bus),
                    child: Padding(
                      padding: const EdgeInsets.symmetric(vertical: 7),
                      child: Row(children: [
                        SizedBox(width: 42, child: Text(f.bus, style: const TextStyle(color: WcanColors.accent, fontSize: 11))),
                        SizedBox(width: 82, child: Text(f.idText, style: const TextStyle(fontFamily: 'monospace', fontSize: 11))),
                        Expanded(
                          child: Text(f.dataText,
                              style: const TextStyle(fontFamily: 'monospace', fontSize: 10, color: WcanColors.muted)),
                        ),
                        Text('×${s.count}', style: const TextStyle(color: WcanColors.accent, fontSize: 10)),
                      ]),
                    ),
                  );
                },
              )
            : ListView.separated(
                padding: const EdgeInsets.all(12),
                itemCount: snapshot.length,
                separatorBuilder: (_, __) => const Divider(height: 1),
                itemBuilder: (context, index) {
                  final f = snapshot[index];
                  return InkWell(
                    onTap: () => _openSingleId(f.channel, f.canId, f.idText, f.bus),
                    child: Padding(
                      padding: const EdgeInsets.symmetric(vertical: 5),
                      child: Row(children: [
                        SizedBox(width: 42, child: Text(f.bus, style: const TextStyle(color: WcanColors.accent, fontSize: 11))),
                        SizedBox(width: 82, child: Text(f.idText, style: const TextStyle(fontFamily: 'monospace', fontSize: 11))),
                        Expanded(
                          child: Text(f.dataText,
                              style: const TextStyle(fontFamily: 'monospace', fontSize: 10, color: WcanColors.muted)),
                        ),
                        Text('${f.dlc}', style: const TextStyle(color: WcanColors.dim, fontSize: 9)),
                      ]),
                    ),
                  );
                },
              ),
      ),
    ]);
  }
}

class _IdSummary {
  CanFrame latest;
  int count;
  _IdSummary(this.latest, this.count);
}

class _SingleIdSheet extends StatefulWidget {
  final SignalStore store;
  final int channel;
  final int canId;
  final String idText;
  final String bus;

  const _SingleIdSheet({
    required this.store,
    required this.channel,
    required this.canId,
    required this.idText,
    required this.bus,
  });

  @override
  State<_SingleIdSheet> createState() => _SingleIdSheetState();
}

class _SingleIdSheetState extends State<_SingleIdSheet> {
  bool paused = false;
  Timer? timer;

  @override
  void initState() {
    super.initState();
    timer = Timer.periodic(const Duration(milliseconds: 300), (_) {
      if (!paused && mounted) setState(() {});
    });
  }

  @override
  void dispose() {
    timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final frames = widget.store.rawFrames.reversed
        .where((f) => f.channel == widget.channel && f.canId == widget.canId)
        .take(50)
        .toList();

    return SizedBox(
      height: MediaQuery.of(context).size.height * 0.65,
      child: Column(children: [
        Padding(
          padding: const EdgeInsets.fromLTRB(16, 12, 8, 8),
          child: Row(children: [
            Text('单 ID 监视 · ${widget.bus} (CH${widget.channel}) ${widget.idText}',
                style: const TextStyle(fontWeight: FontWeight.w700, fontSize: 14)),
            const Spacer(),
            IconButton(
              onPressed: () => setState(() => paused = !paused),
              icon: Icon(paused ? Icons.play_arrow : Icons.pause),
            ),
            IconButton(
              onPressed: () => Navigator.pop(context),
              icon: const Icon(Icons.close),
            ),
          ]),
        ),
        const Divider(height: 1),
        Expanded(
          child: frames.isEmpty
              ? const Center(child: Text('暂无该 ID 报文', style: TextStyle(color: WcanColors.muted)))
              : ListView.separated(
                  padding: const EdgeInsets.all(12),
                  itemCount: frames.length,
                  separatorBuilder: (_, __) => const Divider(height: 1),
                  itemBuilder: (_, i) {
                    final f = frames[i];
                    final t = f.receivedAt;
                    final ts =
                        '${t.hour.toString().padLeft(2, '0')}:${t.minute.toString().padLeft(2, '0')}:${t.second.toString().padLeft(2, '0')}.${t.millisecond.toString().padLeft(3, '0')}';
                    return Padding(
                      padding: const EdgeInsets.symmetric(vertical: 5),
                      child: Row(children: [
                        SizedBox(width: 86, child: Text(ts, style: const TextStyle(color: WcanColors.muted, fontSize: 10))),
                        Expanded(
                          child: Text(f.dataText, style: const TextStyle(fontFamily: 'monospace', fontSize: 11)),
                        ),
                        Text('DLC ${f.dlc}', style: const TextStyle(color: WcanColors.dim, fontSize: 10)),
                      ]),
                    );
                  },
                ),
        ),
      ]),
    );
  }
}

// ============================================================================
// 2. CAN 收发 (波特率配置 + 单帧发送 + 多条批量发送 & 本地预设)
// ============================================================================
class _TxRow {
  bool enabled;
  int channel;
  String id;
  bool ext;
  bool rtr;
  int dlc;
  String data;

  _TxRow({
    this.enabled = true,
    this.channel = 1,
    this.id = '0x123',
    this.ext = false,
    this.rtr = false,
    this.dlc = 8,
    this.data = '1122334455667788',
  });

  Map<String, dynamic> toJson() => {
        'enabled': enabled,
        'channel': channel,
        'id': id,
        'ext': ext,
        'rtr': rtr,
        'dlc': dlc,
        'data': data,
      };

  factory _TxRow.fromJson(Map<String, dynamic> j) => _TxRow(
        enabled: j['enabled'] != false,
        channel: (j['channel'] as num?)?.toInt() ?? 1,
        id: j['id']?.toString() ?? '0x123',
        ext: j['ext'] == true,
        rtr: j['rtr'] == true,
        dlc: (j['dlc'] as num?)?.toInt() ?? 8,
        data: j['data']?.toString() ?? '',
      );
}

class _CanTxTab extends StatefulWidget {
  final BoardApi api;
  const _CanTxTab({required this.api});

  @override
  State<_CanTxTab> createState() => _CanTxTabState();
}

class _CanTxTabState extends State<_CanTxTab> {
  static const _presetPrefKey = 'wcan_v2_tx_presets';
  static const _bitrates = [125000, 250000, 500000, 1000000];

  int can1Bitrate = 500000;
  int can2Bitrate = 500000;
  String bitrateStatus = '未读取';

  int txChannel = 1;
  final txIdCtrl = TextEditingController(text: '0x123');
  bool txExt = false;
  bool txRtr = false;
  int txDlc = 8;
  final txDataCtrl = TextEditingController(text: '11 22 33 44 55 66 77 88');
  String txStatus = '就绪';
  bool busy = false;

  List<_TxRow> batchRows = [_TxRow()];
  String batchStatus = '';
  Map<String, List<_TxRow>> presets = {};

  @override
  void initState() {
    super.initState();
    _loadPresets();
    _loadCanConfig();
  }

  @override
  void dispose() {
    txIdCtrl.dispose();
    txDataCtrl.dispose();
    super.dispose();
  }

  Future<void> _loadPresets() async {
    final prefs = await SharedPreferences.getInstance();
    final raw = prefs.getString(_presetPrefKey);
    if (raw == null) return;
    try {
      final map = jsonDecode(raw) as Map<String, dynamic>;
      final loaded = <String, List<_TxRow>>{};
      map.forEach((k, v) {
        if (v is List) {
          loaded[k] = v.map((e) => _TxRow.fromJson(Map<String, dynamic>.from(e as Map))).toList();
        }
      });
      if (mounted) setState(() => presets = loaded);
    } catch (_) {}
  }

  Future<void> _savePresets() async {
    final prefs = await SharedPreferences.getInstance();
    final map = presets.map((k, v) => MapEntry(k, v.map((e) => e.toJson()).toList()));
    await prefs.setString(_presetPrefKey, jsonEncode(map));
  }

  Future<void> _loadCanConfig() async {
    try {
      final d = await widget.api.getCanConfig();
      if (!mounted) return;
      if (d['_http_status'] == 200) {
        setState(() {
          can1Bitrate = (d['can1_bitrate'] as num?)?.toInt() ?? can1Bitrate;
          can2Bitrate = (d['can2_bitrate'] as num?)?.toInt() ?? can2Bitrate;
          bitrateStatus = '已同步当前波特率';
        });
      }
    } catch (_) {}
  }

  Future<bool> _confirm(String title, String msg) async {
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: WcanColors.panel,
        title: Text(title),
        content: Text(msg, style: const TextStyle(fontSize: 13)),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx, false), child: const Text('取消')),
          ElevatedButton(onPressed: () => Navigator.pop(ctx, true), child: const Text('确认')),
        ],
      ),
    );
    return ok == true;
  }

  Future<void> _applyBitrate(int ch, int rate) async {
    if (!await ensureAuthenticated(context, widget.api)) return;
    if (!await _confirm('修改波特率', '将 CAN$ch 波特率设为 ${rate ~/ 1000} kbps？切换期间通道会短暂回到 listen-only。')) {
      return;
    }
    setState(() {
      busy = true;
      bitrateStatus = '正在设置 CAN$ch...';
    });
    final err = await widget.api.setCanBitrate(ch, rate);
    if (!mounted) return;
    setState(() {
      busy = false;
      bitrateStatus = err == null ? 'CAN$ch 已设为 ${rate ~/ 1000} kbps' : '设置失败：$err';
    });
  }

  Future<void> _sendSingle() async {
    if (!await ensureAuthenticated(context, widget.api)) return;
    if (!await _confirm('发送 CAN 帧', '确认通过 CAN$txChannel 发送 ${txIdCtrl.text}？')) return;
    setState(() {
      busy = true;
      txStatus = '发送中...';
    });
    final (token, err) = await widget.api.sendCanFrame(
      channel: txChannel,
      idHex: txIdCtrl.text,
      ext: txExt,
      rtr: txRtr,
      dlc: txDlc,
      dataHex: txDataCtrl.text.replaceAll(' ', ''),
    );
    if (!mounted) return;
    if (err != null || token == null) {
      setState(() {
        busy = false;
        txStatus = '发送失败：$err';
      });
      return;
    }
    final res = await widget.api.pollCanTx(token);
    if (!mounted) return;
    setState(() {
      busy = false;
      txStatus = 'token=$token · $res';
    });
  }

  Future<void> _sendBatch() async {
    final enabled = batchRows.where((r) => r.enabled).toList();
    if (enabled.isEmpty) {
      setState(() => batchStatus = '请至少勾选一条发送项');
      return;
    }
    if (!await ensureAuthenticated(context, widget.api)) return;
    if (!await _confirm('批量发送', '确认批量发送 ${enabled.length} 条 CAN 帧？')) return;
    setState(() {
      busy = true;
      batchStatus = '批量发送中...';
    });
    final (tokens, err) = await widget.api.sendCanBatch(enabled
        .map((r) => {
              'channel': r.channel,
              'id': r.id,
              'ext': r.ext,
              'rtr': r.rtr,
              'dlc': r.dlc,
              'data': r.data.replaceAll(' ', ''),
            })
        .toList());
    if (!mounted) return;
    if (err != null) {
      setState(() {
        busy = false;
        batchStatus = '批量失败：$err';
      });
      return;
    }
    setState(() {
      busy = false;
      batchStatus = '已入队 ${tokens.length} 帧 (tokens=${tokens.join(",")})';
    });
  }

  Future<void> _saveCurrentAsPreset() async {
    final ctrl = TextEditingController();
    final name = await showDialog<String>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: WcanColors.panel,
        title: const Text('保存预设'),
        content: TextField(controller: ctrl, decoration: const InputDecoration(labelText: '预设名称')),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx), child: const Text('取消')),
          ElevatedButton(onPressed: () => Navigator.pop(ctx, ctrl.text.trim()), child: const Text('保存')),
        ],
      ),
    );
    ctrl.dispose();
    if (name == null || name.isEmpty) return;
    presets[name] = batchRows.map((e) => _TxRow.fromJson(e.toJson())).toList();
    await _savePresets();
    if (mounted) setState(() => batchStatus = '已保存预设：$name');
  }

  @override
  Widget build(BuildContext context) {
    return ListView(padding: const EdgeInsets.all(12), children: [
      // 波特率配置
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              const Text('CAN 波特率配置', style: TextStyle(fontWeight: FontWeight.w700)),
              const Spacer(),
              IconButton(onPressed: _loadCanConfig, icon: const Icon(Icons.refresh, size: 18)),
            ]),
            Row(children: [
              Expanded(
                child: DropdownButtonFormField<int>(
                  initialValue: _bitrates.contains(can1Bitrate) ? can1Bitrate : 500000,
                  decoration: const InputDecoration(labelText: 'CAN1', isDense: true),
                  items: _bitrates.map((b) => DropdownMenuItem(value: b, child: Text('${b ~/ 1000}k'))).toList(),
                  onChanged: (v) => setState(() => can1Bitrate = v ?? 500000),
                ),
              ),
              const SizedBox(width: 8),
              ElevatedButton(onPressed: busy ? null : () => _applyBitrate(1, can1Bitrate), child: const Text('应用')),
              const SizedBox(width: 12),
              Expanded(
                child: DropdownButtonFormField<int>(
                  initialValue: _bitrates.contains(can2Bitrate) ? can2Bitrate : 500000,
                  decoration: const InputDecoration(labelText: 'CAN2', isDense: true),
                  items: _bitrates.map((b) => DropdownMenuItem(value: b, child: Text('${b ~/ 1000}k'))).toList(),
                  onChanged: (v) => setState(() => can2Bitrate = v ?? 500000),
                ),
              ),
              const SizedBox(width: 8),
              ElevatedButton(onPressed: busy ? null : () => _applyBitrate(2, can2Bitrate), child: const Text('应用')),
            ]),
            const SizedBox(height: 6),
            Text(bitrateStatus, style: const TextStyle(color: WcanColors.muted, fontSize: 11)),
          ]),
        ),
      ),
      const SizedBox(height: 8),
      // 单帧发送
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('单帧发送', style: TextStyle(fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            Row(children: [
              DropdownButton<int>(
                value: txChannel,
                items: const [
                  DropdownMenuItem(value: 1, child: Text('CAN1')),
                  DropdownMenuItem(value: 2, child: Text('CAN2')),
                ],
                onChanged: (v) => setState(() => txChannel = v ?? 1),
              ),
              const SizedBox(width: 8),
              Expanded(child: TextField(controller: txIdCtrl, decoration: const InputDecoration(labelText: 'ID (Hex)', isDense: true))),
              const SizedBox(width: 8),
              DropdownButton<int>(
                value: txDlc,
                items: List.generate(9, (i) => DropdownMenuItem(value: i, child: Text('DLC $i'))),
                onChanged: (v) => setState(() => txDlc = v ?? 8),
              ),
            ]),
            Row(children: [
              Checkbox(value: txExt, onChanged: (v) => setState(() => txExt = v ?? false)),
              const Text('扩展帧', style: TextStyle(fontSize: 12)),
              Checkbox(value: txRtr, onChanged: (v) => setState(() => txRtr = v ?? false)),
              const Text('RTR', style: TextStyle(fontSize: 12)),
            ]),
            TextField(controller: txDataCtrl, decoration: const InputDecoration(labelText: '数据 (Hex)', isDense: true)),
            const SizedBox(height: 8),
            Row(children: [
              ElevatedButton(onPressed: busy ? null : _sendSingle, child: const Text('发送单帧')),
              const SizedBox(width: 12),
              Expanded(child: Text(txStatus, style: const TextStyle(color: WcanColors.muted, fontSize: 11))),
            ]),
          ]),
        ),
      ),
      const SizedBox(height: 8),
      // 多条批量发送 & 预设
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              const Text('多条批量发送 (最多 32 条)', style: TextStyle(fontWeight: FontWeight.w700)),
              const Spacer(),
              if (batchRows.length < 32)
                IconButton(
                  tooltip: '新增一行',
                  onPressed: () => setState(() => batchRows.add(_TxRow())),
                  icon: const Icon(Icons.add_circle_outline, size: 20),
                ),
            ]),
            Wrap(spacing: 8, runSpacing: 6, children: [
              ElevatedButton(onPressed: busy ? null : _sendBatch, child: const Text('一键批量发送')),
              OutlinedButton(onPressed: _saveCurrentAsPreset, child: const Text('存为预设')),
              if (presets.isNotEmpty)
                PopupMenuButton<String>(
                  child: const Chip(label: Text('载入预设')),
                  onSelected: (name) {
                    final list = presets[name];
                    if (list != null) {
                      setState(() {
                        batchRows = list.map((e) => _TxRow.fromJson(e.toJson())).toList();
                        batchStatus = '已载入预设：$name';
                      });
                    }
                  },
                  itemBuilder: (_) => presets.keys
                      .map((k) => PopupMenuItem(value: k, child: Text(k)))
                      .toList(),
                ),
            ]),
            if (batchStatus.isNotEmpty) ...[
              const SizedBox(height: 6),
              Text(batchStatus, style: const TextStyle(color: WcanColors.accent, fontSize: 11)),
            ],
            const Divider(),
            for (var i = 0; i < batchRows.length; i++) _buildBatchRow(i),
          ]),
        ),
      ),
    ]);
  }

  Widget _buildBatchRow(int i) {
    final r = batchRows[i];
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(children: [
        Checkbox(value: r.enabled, onChanged: (v) => setState(() => r.enabled = v ?? true)),
        DropdownButton<int>(
          value: r.channel,
          items: const [
            DropdownMenuItem(value: 1, child: Text('C1', style: TextStyle(fontSize: 12))),
            DropdownMenuItem(value: 2, child: Text('C2', style: TextStyle(fontSize: 12))),
          ],
          onChanged: (v) => setState(() => r.channel = v ?? 1),
        ),
        const SizedBox(width: 4),
        SizedBox(
          width: 68,
          child: TextFormField(
            initialValue: r.id,
            decoration: const InputDecoration(isDense: true, hintText: 'ID'),
            style: const TextStyle(fontSize: 11, fontFamily: 'monospace'),
            onChanged: (v) => r.id = v,
          ),
        ),
        const SizedBox(width: 4),
        Expanded(
          child: TextFormField(
            initialValue: r.data,
            decoration: const InputDecoration(isDense: true, hintText: 'Hex'),
            style: const TextStyle(fontSize: 11, fontFamily: 'monospace'),
            onChanged: (v) => r.data = v,
          ),
        ),
        IconButton(
          tooltip: '删除行',
          onPressed: batchRows.length <= 1 ? null : () => setState(() => batchRows.removeAt(i)),
          icon: const Icon(Icons.delete_outline, size: 18),
        ),
      ]),
    );
  }
}

// ============================================================================
// 3. SD 管理 (状态/配额 + 断电复位 + 文件列表与删除)
// ============================================================================
class _SdManageTab extends StatefulWidget {
  final BoardApi api;
  const _SdManageTab({required this.api});

  @override
  State<_SdManageTab> createState() => _SdManageTabState();
}

class _SdManageTabState extends State<_SdManageTab> {
  bool loading = false;
  String status = '';
  bool cardPresent = false;
  List<String> folders = [];
  String? selectedFolder;
  List<Map<String, dynamic>> files = [];

  @override
  void initState() {
    super.initState();
    _refresh();
  }

  Future<void> _refresh() async {
    setState(() => loading = true);
    try {
      final stats = await widget.api.getStats();
      final fResp = await widget.api.getSdFolders();
      final list = ((fResp['folders'] as List?) ?? [])
          .map((e) => (e as Map)['name']?.toString() ?? '')
          .where((s) => s.isNotEmpty)
          .toList();
      final target = (selectedFolder != null && list.contains(selectedFolder))
          ? selectedFolder!
          : (list.isNotEmpty ? list.first : '');
      List<Map<String, dynamic>> fileList = [];
      if (target.isNotEmpty) {
        final fl = await widget.api.getSdFiles(target);
        fileList = ((fl['files'] as List?) ?? []).map((e) => Map<String, dynamic>.from(e as Map)).toList();
      }
      if (!mounted) return;
      setState(() {
        loading = false;
        cardPresent = stats['card_present'] == true;
        folders = list;
        selectedFolder = target.isEmpty ? null : target;
        files = fileList;
        status = cardPresent ? 'SD 卡在线' : '未检测到 SD 卡';
      });
    } catch (e) {
      if (!mounted) return;
      setState(() {
        loading = false;
        status = '读取失败：$e';
      });
    }
  }

  Future<void> _powerCycle() async {
    if (!await ensureAuthenticated(context, widget.api)) return;
    setState(() => loading = true);
    final err = await widget.api.powerCycleSd();
    if (!mounted) return;
    setState(() => status = err == null ? 'SD 已断电复位，正在重新挂载' : '复位失败：$err');
    await Future.delayed(const Duration(milliseconds: 600));
    if (mounted) await _refresh();
  }

  Future<void> _deleteFile(String path) async {
    if (!await ensureAuthenticated(context, widget.api)) return;
    final err = await widget.api.deleteSdFile(path);
    if (!mounted) return;
    setState(() => status = err == null ? '已删除 $path' : '删除失败：$err');
    await _refresh();
  }

  @override
  Widget build(BuildContext context) {
    return ListView(padding: const EdgeInsets.all(12), children: [
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Row(children: [
            Icon(cardPresent ? Icons.sd_card : Icons.sd_card_alert,
                color: cardPresent ? WcanColors.accent : WcanColors.red),
            const SizedBox(width: 8),
            Expanded(child: Text(status, style: const TextStyle(fontSize: 12))),
            OutlinedButton(onPressed: loading ? null : _powerCycle, child: const Text('SD 复位')),
            IconButton(onPressed: loading ? null : _refresh, icon: const Icon(Icons.refresh)),
          ]),
        ),
      ),
      const SizedBox(height: 8),
      if (folders.isNotEmpty)
        DropdownButtonFormField<String>(
          initialValue: selectedFolder,
          decoration: const InputDecoration(labelText: '选择小时目录', isDense: true),
          items: folders.map((f) => DropdownMenuItem(value: f, child: Text(f))).toList(),
          onChanged: (v) async {
            if (v == null) return;
            setState(() => selectedFolder = v);
            final fl = await widget.api.getSdFiles(v);
            if (!mounted) return;
            setState(() {
              files = ((fl['files'] as List?) ?? []).map((e) => Map<String, dynamic>.from(e as Map)).toList();
            });
          },
        ),
      const SizedBox(height: 8),
      if (loading) const LinearProgressIndicator(),
      for (final f in files)
        Card(
          child: ListTile(
            dense: true,
            title: Text(f['name']?.toString() ?? '', style: const TextStyle(fontSize: 12, fontFamily: 'monospace')),
            subtitle: Text('${f['size'] ?? 0} B', style: const TextStyle(fontSize: 10, color: WcanColors.muted)),
            trailing: IconButton(
              icon: const Icon(Icons.delete_outline, color: WcanColors.red, size: 20),
              onPressed: () {
                final folder = f['folder']?.toString() ?? selectedFolder ?? '';
                final name = f['name']?.toString() ?? '';
                final path = folder.isEmpty ? name : '$folder/$name';
                _deleteFile(path);
              },
            ),
          ),
        ),
    ]);
  }
}

// ============================================================================
// 4. 设备 / RTC / Wi-Fi
// ============================================================================
class _DeviceTab extends StatefulWidget {
  final BoardApi api;
  const _DeviceTab({required this.api});

  @override
  State<_DeviceTab> createState() => _DeviceTabState();
}

class _DeviceTabState extends State<_DeviceTab> {
  String rtcInfo = '未读取';
  String statsInfo = '未读取';
  String wifiStatus = '';
  final ssidCtrl = TextEditingController();
  final passCtrl = TextEditingController();
  bool busy = false;

  @override
  void initState() {
    super.initState();
    _refreshAll();
  }

  @override
  void dispose() {
    ssidCtrl.dispose();
    passCtrl.dispose();
    super.dispose();
  }

  Future<void> _refreshAll() async {
    try {
      final t = await widget.api.getTime();
      final w = await widget.api.getWifi();
      final s = await widget.api.getStats();
      if (!mounted) return;
      setState(() {
        rtcInfo = 'ESP: ${t['esp_time'] ?? '-'}\nSTM32 RTC: ${t['stm32_time'] ?? '-'}';
        ssidCtrl.text = w['ssid']?.toString() ?? ssidCtrl.text;
        wifiStatus = 'STA IP: ${w['ip'] ?? '未连接'}';
        statsInfo = '固件: ${s['firmware'] ?? '-'}\n'
            'CAN1/2 帧: ${s['can1_rx'] ?? '-'} / ${s['can2_rx'] ?? '-'}\n'
            'SD 写入/丢弃: ${s['sd_written'] ?? '-'} / ${s['sd_dropped'] ?? '-'}';
      });
    } catch (e) {
      if (!mounted) return;
      setState(() => statsInfo = '读取失败：$e');
    }
  }

  Future<void> _syncRtc() async {
    if (!await ensureAuthenticated(context, widget.api)) return;
    setState(() => busy = true);
    final epoch = DateTime.now().millisecondsSinceEpoch ~/ 1000;
    final res = await widget.api.syncTime(epoch, force: true);
    if (!mounted) return;
    setState(() {
      busy = false;
      rtcInfo = '已发送校准 (epoch=$epoch)\nSTM32 RTC: ${res['stm32_time'] ?? '等待同步'}';
    });
  }

  Future<void> _saveWifi() async {
    if (ssidCtrl.text.trim().isEmpty) {
      setState(() => wifiStatus = 'SSID 不能为空');
      return;
    }
    if (!await ensureAuthenticated(context, widget.api)) return;
    setState(() => busy = true);
    final err = await widget.api.saveWifi(ssidCtrl.text.trim(), passCtrl.text);
    if (!mounted) return;
    setState(() {
      busy = false;
      wifiStatus = err == null ? 'Wi-Fi STA 已保存，板子将尝试连接' : '保存失败：$err';
    });
  }

  @override
  Widget build(BuildContext context) {
    return ListView(padding: const EdgeInsets.all(12), children: [
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              const Text('STM32 RTC 时间校准', style: TextStyle(fontWeight: FontWeight.w700)),
              const Spacer(),
              ElevatedButton(onPressed: busy ? null : _syncRtc, child: const Text('手动校准 RTC')),
            ]),
            const SizedBox(height: 6),
            Text(rtcInfo, style: const TextStyle(color: WcanColors.muted, fontSize: 12)),
          ]),
        ),
      ),
      const SizedBox(height: 8),
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            const Text('Wi-Fi 2.4G STA 配置', style: TextStyle(fontWeight: FontWeight.w700)),
            const SizedBox(height: 8),
            TextField(controller: ssidCtrl, decoration: const InputDecoration(labelText: '热点名称 (仅 2.4 GHz)', isDense: true)),
            const SizedBox(height: 8),
            TextField(controller: passCtrl, obscureText: true, decoration: const InputDecoration(labelText: '热点密码', isDense: true)),
            const SizedBox(height: 8),
            Row(children: [
              ElevatedButton(onPressed: busy ? null : _saveWifi, child: const Text('保存并连接')),
              const SizedBox(width: 12),
              Expanded(child: Text(wifiStatus, style: const TextStyle(color: WcanColors.muted, fontSize: 11))),
            ]),
          ]),
        ),
      ),
      const SizedBox(height: 8),
      Card(
        child: Padding(
          padding: const EdgeInsets.all(12),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              const Text('板卡状态', style: TextStyle(fontWeight: FontWeight.w700)),
              const Spacer(),
              IconButton(onPressed: _refreshAll, icon: const Icon(Icons.refresh, size: 18)),
            ]),
            Text(statsInfo, style: const TextStyle(color: WcanColors.muted, fontSize: 12)),
          ]),
        ),
      ),
    ]);
  }
}
