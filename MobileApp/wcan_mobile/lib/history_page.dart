import 'package:flutter/material.dart';

import 'curves.dart';
import 'history.dart';
import 'settings.dart';
import 'theme.dart';

class HistoryPage extends StatefulWidget {
  final AppSettings settings;
  const HistoryPage({super.key, required this.settings});
  @override
  State<HistoryPage> createState() => _HistoryPageState();
}

class _HistoryPageState extends State<HistoryPage> {
  final api = BoardApi(AppSettings());
  List<String> folders = [];
  String? currentFolder;
  List<Map<String, dynamic>> files = [];
  final Set<String> selected = {};
  bool busy = false;
  String status = '读取 SD 文件列表…';
  double progress = 0;
  HistoryResult? result;
  List<CurveSeries> curves = [];
  int windowSeconds = 1800;

  @override
  void initState() {
    super.initState();
    api.settings.host = widget.settings.host;
    api.settings.can1Bus = widget.settings.can1Bus;
    api.settings.can2Bus = widget.settings.can2Bus;
    curves = defaultCurves(widget.settings);
    refresh();
  }

  Future<void> refresh() async {
    setState(() => status = '读取 SD 文件列表…');
    try {
      final list = await api.folders();
      if (!mounted) return;
      setState(() {
        folders = list;
        currentFolder = currentFolder != null && list.contains(currentFolder) ? currentFolder : (list.isNotEmpty ? list.last : null);
      });
      if (currentFolder != null) await loadFolder(currentFolder!);
    } catch (error) {
      if (mounted) setState(() => status = 'SD 列表失败：$error');
    }
  }

  Future<void> loadFolder(String folder) async {
    setState(() {
      currentFolder = folder;
      status = '读取 $folder …';
    });
    try {
      final list = await api.files(folder);
      if (!mounted) return;
      setState(() {
        files = list;
        selected.clear();
        status = '${list.length} 个文件';
      });
    } catch (error) {
      if (mounted) setState(() => status = '读取失败：$error');
    }
  }

  Future<void> lastThreeHours() async {
    if (folders.isEmpty) return;
    final recent = folders.sublist(folders.length >= 3 ? folders.length - 3 : 0);
    final merged = <Map<String, dynamic>>[];
    for (final folder in recent) {
      try {
        merged.addAll(await api.files(folder));
      } catch (_) {}
    }
    merged.sort((a, b) => (a['name'] ?? '').toString().compareTo((b['name'] ?? '').toString()));
    setState(() {
      files = merged;
      selected
        ..clear()
        ..addAll(merged.where((e) => e['active'] != true).map((e) => e['name'].toString()));
      status = '最近 3 个文件夹 · ${merged.length} 个文件';
      windowSeconds = 10800;
    });
  }

  void selectAll() {
    setState(() {
      selected
        ..clear()
        ..addAll(files.where((e) => e['active'] != true).map((e) => e['name'].toString()));
    });
  }

  Future<void> download() async {
    if (selected.isEmpty || busy) return;
    setState(() {
      busy = true;
      progress = 0;
      status = '开始导入 ${selected.length} 个文件…';
      result = null;
    });
    try {
      final imported = await importHistory(
        api: api,
        settings: widget.settings,
        names: selected.toList(),
        onProgress: (done, total, detail) {
          if (!mounted) return;
          setState(() {
            progress = total == 0 ? 0 : done / total;
            status = '[$done/$total] $detail';
          });
        },
      );
      if (!mounted) return;
      setState(() {
        result = imported;
        status = '已导入 ${imported.frames} 帧 · ${imported.files} 个文件'
            '${imported.errors.isEmpty ? '' : ' · 跳过 ${imported.errors.length}'}';
      });
    } catch (error) {
      if (mounted) setState(() => status = '导入失败：$error');
    } finally {
      if (mounted) setState(() => busy = false);
    }
  }

  Future<void> pickCurves() async {
    final catalog = curatedSeries(widget.settings);
    final chosen = <String>{...curves.map((e) => e.key)};
    final result = await showModalBottomSheet<List<String>>(
      context: context,
      isScrollControlled: true,
      backgroundColor: WcanColors.panel,
      builder: (context) => StatefulBuilder(builder: (context, setModal) {
        return SizedBox(
          height: MediaQuery.of(context).size.height * 0.7,
          child: Column(children: [
            Padding(
              padding: const EdgeInsets.fromLTRB(14, 10, 14, 4),
              child: Row(children: [
                Text('历史曲线 ${chosen.length}/10', style: const TextStyle(fontSize: 16, fontWeight: FontWeight.w700)),
                const Spacer(),
                TextButton(onPressed: () => Navigator.pop(context, chosen.toList()), child: const Text('完成')),
              ]),
            ),
            Expanded(child: ListView(
              children: catalog.map((item) => CheckboxListTile(
                dense: true,
                value: chosen.contains(item.key),
                activeColor: WcanColors.accent,
                title: Text(item.label, style: TextStyle(color: item.color, fontSize: 12)),
                subtitle: Text(item.unit, style: const TextStyle(color: WcanColors.dim, fontSize: 10)),
                onChanged: (v) => setModal(() {
                  if (v == true) {
                    if (chosen.length < 10) chosen.add(item.key);
                  } else {
                    chosen.remove(item.key);
                  }
                }),
              )).toList(),
            )),
          ]),
        );
      }),
    );
    if (result == null) return;
    setState(() => curves = catalog.where((e) => result.contains(e.key)).toList());
  }

  @override
  Widget build(BuildContext context) {
    final rangeEnd = result == null ? 0.0 : result!.maxTime;
    final rangeStart = result == null ? 0.0 : ((rangeEnd - windowSeconds) < result!.minTime ? result!.minTime : (rangeEnd - windowSeconds).toDouble());
    return Column(children: [
      Padding(
        padding: const EdgeInsets.fromLTRB(12, 8, 12, 4),
        child: Row(children: [
          Expanded(
            child: DropdownButton<String>(
              isExpanded: true,
              value: currentFolder,
              hint: const Text('选择文件夹'),
              dropdownColor: WcanColors.panelAlt,
              items: folders.map((e) => DropdownMenuItem(value: e, child: Text(e))).toList(),
              onChanged: (v) { if (v != null) loadFolder(v); },
            ),
          ),
          IconButton(onPressed: refresh, icon: const Icon(Icons.refresh)),
          IconButton(onPressed: busy ? null : download, icon: const Icon(Icons.download)),
        ]),
      ),
      Padding(
        padding: const EdgeInsets.symmetric(horizontal: 12),
        child: Row(children: [
          TextButton(onPressed: selectAll, child: const Text('全选当前')),
          TextButton(onPressed: busy ? null : lastThreeHours, child: const Text('最近 3 小时')),
          IconButton(onPressed: busy ? null : pickCurves, icon: const Icon(Icons.tune, size: 18), tooltip: '选择曲线'),
          const Spacer(),
          Flexible(child: Text(status, overflow: TextOverflow.ellipsis, style: const TextStyle(color: WcanColors.muted, fontSize: 10))),
        ]),
      ),
      if (busy) LinearProgressIndicator(value: progress == 0 ? null : progress, minHeight: 3),
      Expanded(
        child: ListView(
          padding: const EdgeInsets.all(12),
          children: [
            ...files.map((file) {
              final name = file['name'].toString();
              final active = file['active'] == true;
              return CheckboxListTile(
                dense: true,
                value: selected.contains(name),
                onChanged: active || busy ? null : (v) {
                  setState(() {
                    if (v == true) { selected.add(name); } else { selected.remove(name); }
                  });
                },
                title: Text(name.split('/').last, style: const TextStyle(fontSize: 12)),
                subtitle: Text('${file['folder'] ?? ''} · ${((file['size'] ?? 0) / 1024).toStringAsFixed(1)} KB · ${file['records'] ?? 0} 条',
                    style: const TextStyle(color: WcanColors.dim, fontSize: 10)),
              );
            }),
            if (result != null) ...[
              const Divider(height: 22),
              Row(children: [
                Text('${(result!.samples.length)} 采样', style: const TextStyle(color: WcanColors.muted, fontSize: 11)),
                const Spacer(),
                DropdownButton<int>(
                  value: windowSeconds,
                  underline: const SizedBox(),
                  dropdownColor: WcanColors.panelAlt,
                  items: const [
                    DropdownMenuItem(value: 300, child: Text('5 min')),
                    DropdownMenuItem(value: 1800, child: Text('30 min')),
                    DropdownMenuItem(value: 3600, child: Text('1 h')),
                    DropdownMenuItem(value: 10800, child: Text('3 h')),
                  ],
                  onChanged: (v) => setState(() => windowSeconds = v ?? 1800),
                ),
              ]),
              Text('ZIP 已保存：${result!.savedZip}', style: const TextStyle(color: WcanColors.dim, fontSize: 9)),
              const SizedBox(height: 8),
              ...curves.map((series) {
                final points = result!.samples
                    .where((s) => s.values.containsKey(series.key))
                    .map((s) => (t: s.epoch, v: s.values[series.key]!))
                    .toList();
                return Padding(
                  padding: const EdgeInsets.only(bottom: 8),
                  child: Panel(
                    child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                      Row(children: [
                        Text('${series.label} [${series.unit}]', style: TextStyle(color: series.color, fontSize: 12)),
                        const Spacer(),
                        Text(points.isEmpty ? '--' : '${points.last.v.toStringAsFixed(2)} ${series.unit}',
                            style: const TextStyle(fontWeight: FontWeight.w700)),
                      ]),
                      MiniChart(series: series, points: points, start: rangeStart, end: rangeEnd),
                    ]),
                  ),
                );
              }),
            ],
          ],
        ),
      ),
    ]);
  }
}
