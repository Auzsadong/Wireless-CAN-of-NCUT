import 'dart:async';

import 'package:flutter/material.dart';

import 'battery.dart';
import 'board_api.dart';
import 'curve_page.dart';
import 'dashboard.dart';
import 'debug_page.dart';
import 'history_page.dart';
import 'settings.dart';
import 'store.dart';
import 'theme.dart';
import 'transport.dart';

void main() {
  runApp(const WcanApp());
}

class WcanApp extends StatefulWidget {
  const WcanApp({super.key});
  @override
  State<WcanApp> createState() => _WcanAppState();
}

class _WcanAppState extends State<WcanApp> {
  final store = SignalStore();
  late AppSettings settings;
  late BoardApi boardApi;
  WcanTransport? transport;
  bool ready = false;
  int tab = 0;
  final revision = ValueNotifier<int>(0);
  final navigatorKey = GlobalKey<NavigatorState>();
  final dashboardScroll = ScrollController();
  final batteryScroll = ScrollController();
  Timer? ticker;

  @override
  void initState() {
    super.initState();
    ticker = Timer.periodic(const Duration(milliseconds: 250), (_) => revision.value++);
    _load();
  }

  Future<void> _load() async {
    settings = await AppSettings.load();
    boardApi = BoardApi(settings.httpBase);
    transport = WcanTransport(store, settings, onChanged: () => revision.value++);
    if (mounted) setState(() => ready = true);
    // Do not block the UI on an unreachable default host. The app is usable
    // immediately and reconnects automatically once the phone joins the AP.
    transport!.connect();
  }

  @override
  void dispose() {
    ticker?.cancel();
    transport?.dispose();
    dashboardScroll.dispose();
    batteryScroll.dispose();
    super.dispose();
  }

  Future<void> _openSettings() async {
    final result = await showDialog<AppSettings>(
      context: navigatorKey.currentContext!,
      builder: (_) => SettingsDialog(settings: settings),
    );
    if (result == null) return;
    await result.save();
    setState(() => settings = result);
    boardApi.updateBase(settings.httpBase);
    transport?.dispose();
    transport = WcanTransport(store, settings, onChanged: () => revision.value++);
    transport!.connect();
  }

  @override
  Widget build(BuildContext context) {
    if (!ready) {
      return MaterialApp(
        debugShowCheckedModeBanner: false,
        theme: buildTheme(),
        home: const Scaffold(body: Center(child: CircularProgressIndicator())),
      );
    }
    final pages = [
      DashboardPage(store: store, settings: settings, revision: revision, controller: dashboardScroll),
      BatteryPage(store: store, settings: settings, revision: revision, controller: batteryScroll, api: boardApi),
      CurvePage(store: store, settings: settings),
      HistoryPage(key: ValueKey(settings.host), settings: settings),
      DebugPage(store: store, api: boardApi),
    ];
    return MaterialApp(
      debugShowCheckedModeBanner: false,
      title: 'WCAN 监控台',
      theme: buildTheme(),
      navigatorKey: navigatorKey,
      home: Scaffold(
        appBar: AppBar(
          title: const Row(children: [
            Text('WCAN', style: TextStyle(fontWeight: FontWeight.w800, letterSpacing: 1)),
            SizedBox(width: 8),
            Text('V2.0', style: TextStyle(fontSize: 12, color: WcanColors.accent)),
          ]),
          actions: [
            ValueListenableBuilder<int>(
              valueListenable: revision,
              builder: (_, __, ___) {
                final online = transport?.status == 'online';
                return Row(children: [
                  Container(
                    padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 5),
                    decoration: BoxDecoration(
                      color: (online ? WcanColors.accent : WcanColors.red).withOpacity(0.12),
                      borderRadius: BorderRadius.circular(20),
                    ),
                    child: Text(online ? 'LINKED' : 'OFFLINE',
                        style: TextStyle(color: online ? WcanColors.accent : WcanColors.red, fontSize: 10)),
                  ),
                  const SizedBox(width: 4),
                ]);
              },
            ),
            ListenableBuilder(
              listenable: boardApi,
              builder: (_, __) => IconButton(
                tooltip: boardApi.loggedIn ? '已登录管理员' : '管理员登录',
                onPressed: () => showAuthDialog(navigatorKey.currentContext!, boardApi),
                icon: Icon(
                  boardApi.loggedIn ? Icons.lock_open : Icons.lock_outline,
                  size: 20,
                  color: boardApi.loggedIn ? WcanColors.accent : WcanColors.muted,
                ),
              ),
            ),
            IconButton(onPressed: _openSettings, icon: const Icon(Icons.settings, size: 20)),
            IconButton(onPressed: () => transport?.reconnect(), icon: const Icon(Icons.refresh, size: 20)),
          ],
        ),
        body: SizedBox.expand(
          child: IndexedStack(index: tab, children: pages),
        ),
        floatingActionButton: FloatingActionButton.small(
          tooltip: '设置',
          onPressed: _openSettings,
          child: const Icon(Icons.settings),
        ),
        bottomNavigationBar: NavigationBar(
          selectedIndex: tab,
          height: 62,
          onDestinationSelected: (index) => setState(() => tab = index),
          destinations: const [
            NavigationDestination(icon: Icon(Icons.speed), label: '整车'),
            NavigationDestination(icon: Icon(Icons.battery_charging_full), label: '电池'),
            NavigationDestination(icon: Icon(Icons.show_chart), label: '曲线'),
            NavigationDestination(icon: Icon(Icons.history), label: '历史'),
            NavigationDestination(icon: Icon(Icons.build_circle_outlined), label: '调试'),
          ],
        ),
      ),
    );
  }
}

class SettingsDialog extends StatefulWidget {
  final AppSettings settings;
  const SettingsDialog({super.key, required this.settings});
  @override
  State<SettingsDialog> createState() => _SettingsDialogState();
}

class _SettingsDialogState extends State<SettingsDialog> {
  late final host = TextEditingController(text: widget.settings.host);
  late final gear = TextEditingController(text: '${widget.settings.gearRatio}');
  late final tire = TextEditingController(text: '${widget.settings.tireCircumferenceM}');
  late final batMin = TextEditingController(text: '${widget.settings.batteryMinV}');
  late final batMax = TextEditingController(text: '${widget.settings.batteryMaxV}');
  late final cellMin = TextEditingController(text: '${widget.settings.cellMinV}');
  late final cellMax = TextEditingController(text: '${widget.settings.cellMaxV}');

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      title: const Text('设置'),
      content: SingleChildScrollView(
        child: Column(mainAxisSize: MainAxisSize.min, children: [
          TextField(controller: host, decoration: const InputDecoration(labelText: '板子地址 / WebSocket URL')),
          const SizedBox(height: 8),
          TextField(controller: gear, keyboardType: TextInputType.number, decoration: const InputDecoration(labelText: '传动比')),
          const SizedBox(height: 8),
          TextField(controller: tire, keyboardType: TextInputType.number, decoration: const InputDecoration(labelText: '轮胎周长 m')),
          const SizedBox(height: 8),
          Row(children: [
            Expanded(child: TextField(controller: batMin, decoration: const InputDecoration(labelText: '电池最低 V'))),
            const SizedBox(width: 8),
            Expanded(child: TextField(controller: batMax, decoration: const InputDecoration(labelText: '电池最高 V'))),
          ]),
          const SizedBox(height: 8),
          Row(children: [
            Expanded(child: TextField(controller: cellMin, decoration: const InputDecoration(labelText: '单体最低 V'))),
            const SizedBox(width: 8),
            Expanded(child: TextField(controller: cellMax, decoration: const InputDecoration(labelText: '单体最高 V'))),
          ]),
        ]),
      ),
      actions: [
        TextButton(onPressed: () => Navigator.pop(context), child: const Text('取消')),
        FilledButton(
          onPressed: () {
            widget.settings
              ..host = host.text.trim()
              ..gearRatio = double.tryParse(gear.text) ?? 8
              ..tireCircumferenceM = double.tryParse(tire.text) ?? 1.9
              ..batteryMinV = double.tryParse(batMin.text) ?? 360
              ..batteryMaxV = double.tryParse(batMax.text) ?? 400
              ..cellMinV = double.tryParse(cellMin.text) ?? 3.2
              ..cellMaxV = double.tryParse(cellMax.text) ?? 4.2;
            Navigator.pop(context, widget.settings);
          },
          child: const Text('保存'),
        ),
      ],
    );
  }
}
