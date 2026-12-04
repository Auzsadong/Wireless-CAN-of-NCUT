import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'frames.dart';
import 'settings.dart';
import 'store.dart';

class WcanTransport {
  final SignalStore store;
  final void Function()? onChanged;
  AppSettings settings;
  WebSocket? _socket;
  Timer? _retry;
  Timer? _watchdog;
  DateTime? _lastBinary;
  bool _manualClose = false;
  bool _hadBinary = false;
  String status = 'offline';
  String info = '';

  WcanTransport(this.store, this.settings, {this.onChanged}) {
    _watchdog = Timer.periodic(const Duration(seconds: 1), (_) => _checkIdle());
  }

  Future<void> connect() async {
    _manualClose = false;
    _retry?.cancel();
    if (_socket != null) return;
    status = 'connecting';
    onChanged?.call();
    try {
      final socket = await WebSocket.connect(settings.wsUrl).timeout(const Duration(seconds: 6));
      _socket = socket;
      status = 'online';
      _lastBinary = DateTime.now();
      _hadBinary = false;
      onChanged?.call();
      socket.listen(
        _onData,
        onDone: _onDone,
        onError: (_) => _onDone(),
        cancelOnError: true,
      );
    } catch (_) {
      _socket = null;
      status = 'offline';
      onChanged?.call();
      _scheduleRetry();
    }
  }

  void _onData(dynamic data) {
    if (data is String) {
      info = data;
      onChanged?.call();
      return;
    }
    if (data is! List<int>) return;
    final bytes = Uint8List.fromList(data);
    final frames = parseWdc1(bytes, settings.busFor);
    if (frames.isEmpty) return;
    _lastBinary = DateTime.now();
    _hadBinary = true;
    for (final frame in frames) {
      store.ingest(frame);
    }
    onChanged?.call();
  }

  void _onDone() {
    _socket = null;
    if (!_manualClose) status = 'offline';
    onChanged?.call();
    _scheduleRetry();
  }

  void _scheduleRetry() {
    _retry?.cancel();
    if (_manualClose) return;
    _retry = Timer(const Duration(seconds: 2), connect);
  }

  void _checkIdle() {
    if (status != 'online' || !_hadBinary || _lastBinary == null) return;
    if (DateTime.now().difference(_lastBinary!).inSeconds >= 10) {
      status = 'stale';
      onChanged?.call();
      reconnect();
    }
  }

  void reconnect() {
    _manualClose = true;
    _socket?.close();
    _socket = null;
    status = 'offline';
    onChanged?.call();
    _manualClose = false;
    _scheduleRetry();
  }

  void dispose() {
    _manualClose = true;
    _retry?.cancel();
    _watchdog?.cancel();
    _socket?.close();
  }
}
