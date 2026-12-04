import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:http/http.dart' as http;

import 'theme.dart';

class BoardApi extends ChangeNotifier {
  String _base;
  String? _token;

  BoardApi(this._base);

  String get base => _base;
  bool get loggedIn => _token != null && _token!.isNotEmpty;

  void updateBase(String newBase) {
    if (_base == newBase) return;
    _base = newBase;
    _token = null;
    notifyListeners();
  }

  Map<String, String> _authHeaders({bool form = false}) => {
        if (form) 'Content-Type': 'application/x-www-form-urlencoded',
        if (_token != null) 'Authorization': 'Bearer $_token',
      };

  Future<Map<String, dynamic>> _getJson(String path) async {
    final resp = await http
        .get(Uri.parse('$_base$path'), headers: _authHeaders())
        .timeout(const Duration(seconds: 8));
    if (resp.statusCode == 401) {
      _token = null;
      notifyListeners();
    }
    final data = _decode(resp.body);
    data['_http_status'] = resp.statusCode;
    return data;
  }

  Future<Map<String, dynamic>> _postForm(
    String path,
    Map<String, String> fields,
  ) async {
    final body = fields.entries
        .map((e) => '${e.key}=${Uri.encodeQueryComponent(e.value)}')
        .join('&');
    final resp = await http
        .post(Uri.parse('$_base$path'), headers: _authHeaders(form: true), body: body)
        .timeout(const Duration(seconds: 8));
    if (resp.statusCode == 401) {
      _token = null;
      notifyListeners();
    }
    final data = _decode(resp.body);
    data['_http_status'] = resp.statusCode;
    return data;
  }

  Map<String, dynamic> _decode(String body) {
    try {
      final v = jsonDecode(body);
      return v is Map<String, dynamic> ? v : <String, dynamic>{};
    } catch (_) {
      return <String, dynamic>{};
    }
  }

  String _err(Map<String, dynamic> d, [String fallback = '请求失败']) {
    if (d['error'] != null) return d['error'].toString();
    final st = d['_http_status'];
    return st != null ? 'HTTP $st' : fallback;
  }

  // --- Auth ---
  Future<Map<String, dynamic>> authStatus() => _getJson('/api/auth/status');

  Future<String?> setupPassword(String password) async {
    final d = await _postForm('/api/auth/setup', {'password': password});
    if (d['_http_status'] == 200 && d['token'] != null) {
      _token = d['token'].toString();
      notifyListeners();
      return null;
    }
    return _err(d);
  }

  Future<String?> login(String password) async {
    final d = await _postForm('/api/auth/login', {'password': password});
    if (d['_http_status'] == 200 && d['token'] != null) {
      _token = d['token'].toString();
      notifyListeners();
      return null;
    }
    return _err(d);
  }

  Future<void> logout() async {
    try {
      await _postForm('/api/auth/logout', {});
    } catch (_) {}
    _token = null;
    notifyListeners();
  }

  // --- CAN Config & TX ---
  Future<Map<String, dynamic>> getCanConfig() => _getJson('/api/can/config');

  Future<String?> setCanBitrate(int channel, int bitrate) async {
    final d = await _postForm('/api/can/config', {
      'channel': '$channel',
      'bitrate': '$bitrate',
      'confirm': '1',
    });
    if (d['_http_status'] == 200 && d['ok'] == true) return null;
    return _err(d);
  }

  Future<(int?, String?)> sendCanFrame({
    required int channel,
    required String idHex,
    required bool ext,
    required bool rtr,
    required int dlc,
    required String dataHex,
  }) async {
    final d = await _postForm('/api/can/tx', {
      'channel': '$channel',
      'id': idHex.trim(),
      'ext': ext ? '1' : '0',
      'rtr': rtr ? '1' : '0',
      'dlc': '$dlc',
      'data': dataHex.trim(),
      'confirm': '1',
    });
    if (d['_http_status'] == 200 && d['ok'] == true) {
      return ((d['token'] as num?)?.toInt(), null);
    }
    return (null, _err(d));
  }

  Future<(List<int>, String?)> sendCanBatch(List<Map<String, dynamic>> frames) async {
    final fields = <String, String>{
      'confirm': '1',
      'count': '${frames.length}',
    };
    for (var i = 0; i < frames.length; i++) {
      final f = frames[i];
      fields['f$i'] =
          '${f['channel']}|${f['id']}|${(f['ext'] == true) ? 1 : 0}|${(f['rtr'] == true) ? 1 : 0}|${f['dlc']}|${f['data']}';
    }
    final d = await _postForm('/api/can/tx/batch', fields);
    if (d['_http_status'] == 200 && d['ok'] == true) {
      final list = (d['tokens'] as List?)?.map((e) => (e as num).toInt()).toList() ?? [];
      return (list, null);
    }
    return (<int>[], _err(d));
  }

  Future<Map<String, dynamic>> getCanTxStatus(int token) =>
      _getJson('/api/can/tx?token=$token');

  Future<String> pollCanTx(int token) async {
    for (var i = 0; i < 12; i++) {
      await Future.delayed(const Duration(milliseconds: 120));
      final d = await getCanTxStatus(token);
      if (d['_http_status'] != 200) continue;
      final st = (d['status'] as num?)?.toInt() ?? 3;
      if (st == 0) return '总线 ACK 已确认 (status=0)';
      if (st == 1) return '无 ACK 或总线错误 (status=1)';
      if (st == 2) return '发送邮箱忙 (status=2)';
      if (st == 4) return '发送超时 (status=4)';
    }
    return '已入队等待中 (status=3)';
  }

  Future<String?> setCharging(bool on) async {
    if (!loggedIn) return '需要管理员登录';
    final hex = '11111111111111${on ? '11' : '00'}';
    final (_, err) = await sendCanFrame(
      channel: 2,
      idHex: '0x99',
      ext: false,
      rtr: false,
      dlc: 8,
      dataHex: hex,
    );
    return err;
  }

  // --- RTC Time ---
  Future<Map<String, dynamic>> getTime() => _getJson('/api/time');

  Future<Map<String, dynamic>> syncTime(int unixSeconds, {bool force = true}) =>
      _postForm('/api/time', {
        'epoch': '$unixSeconds',
        'force': force ? '1' : '0',
      });

  // --- SD Management ---
  Future<Map<String, dynamic>> getSdFolders() => _getJson('/api/sd/folders');

  Future<Map<String, dynamic>> getSdFiles(String folder) =>
      _getJson('/api/sd/files?folder=${Uri.encodeQueryComponent(folder)}');

  Future<String?> deleteSdFile(String path) async {
    final d = await _postForm('/api/sd/delete', {'path': path});
    if (d['_http_status'] == 200 && d['ok'] == true) return null;
    return _err(d);
  }

  Future<String?> powerCycleSd() async {
    final d = await _postForm('/api/sd/power_cycle', {});
    if (d['_http_status'] == 200 && d['ok'] == true) return null;
    return _err(d);
  }

  // --- Wi-Fi & Stats ---
  Future<Map<String, dynamic>> getWifi() => _getJson('/api/wifi');

  Future<String?> saveWifi(String ssid, String password) async {
    final d = await _postForm('/api/wifi', {'ssid': ssid, 'password': password});
    if (d['_http_status'] == 200) return null;
    return _err(d);
  }

  Future<Map<String, dynamic>> getStats() => _getJson('/api/stats');
}

Future<bool> ensureAuthenticated(BuildContext context, BoardApi api) async {
  if (api.loggedIn) return true;
  await showAuthDialog(context, api);
  return api.loggedIn;
}

Future<void> showAuthDialog(BuildContext context, BoardApi api) async {
  await showDialog<void>(
    context: context,
    builder: (ctx) => _AuthDialog(api: api),
  );
}

class _AuthDialog extends StatefulWidget {
  final BoardApi api;
  const _AuthDialog({required this.api});

  @override
  State<_AuthDialog> createState() => _AuthDialogState();
}

class _AuthDialogState extends State<_AuthDialog> {
  final _pass = TextEditingController();
  bool _loading = true;
  bool _busy = false;
  bool _configured = true;
  String _status = '';

  @override
  void initState() {
    super.initState();
    _check();
  }

  @override
  void dispose() {
    _pass.dispose();
    super.dispose();
  }

  Future<void> _check() async {
    try {
      final st = await widget.api.authStatus();
      if (!mounted) return;
      setState(() {
        _loading = false;
        _configured = st['configured'] != false;
        if (widget.api.loggedIn) {
          _status = '当前已登录管理员会话（Token 仅存内存）';
        } else if (!_configured) {
          _status = '板子尚未设置管理员密码，请先初始化密码';
        } else {
          _status = '输入 ESP32 管理员密码';
        }
      });
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _loading = false;
        _status = '无法连接板子：$e';
      });
    }
  }

  Future<void> _submit() async {
    final pw = _pass.text;
    if (pw.isEmpty) {
      setState(() => _status = '密码不能为空');
      return;
    }
    setState(() => _busy = true);
    try {
      final err = _configured
          ? await widget.api.login(pw)
          : await widget.api.setupPassword(pw);
      if (!mounted) return;
      if (err == null) {
        Navigator.pop(context);
      } else {
        setState(() {
          _busy = false;
          _status = '失败：$err';
        });
      }
    } catch (e) {
      if (!mounted) return;
      setState(() {
        _busy = false;
        _status = '请求异常：$e';
      });
    }
  }

  @override
  Widget build(BuildContext context) {
    return AlertDialog(
      backgroundColor: WcanColors.panel,
      title: Text(widget.api.loggedIn
          ? '管理员会话'
          : (_configured ? '管理员登录' : '初始化管理员密码')),
      content: _loading
          ? const SizedBox(height: 60, child: Center(child: CircularProgressIndicator()))
          : Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.start, children: [
              Text(_status, style: const TextStyle(color: WcanColors.muted, fontSize: 12)),
              if (!widget.api.loggedIn) ...[
                const SizedBox(height: 12),
                TextField(
                  controller: _pass,
                  obscureText: true,
                  decoration: InputDecoration(labelText: _configured ? '管理员密码' : '设置新密码'),
                  onSubmitted: (_) => _busy ? null : _submit(),
                ),
              ],
            ]),
      actions: [
        TextButton(onPressed: () => Navigator.pop(context), child: const Text('关闭')),
        if (widget.api.loggedIn)
          ElevatedButton(
            onPressed: _busy
                ? null
                : () async {
                    setState(() => _busy = true);
                    await widget.api.logout();
                    if (mounted) Navigator.pop(context);
                  },
            child: const Text('退出登录'),
          )
        else if (!_loading)
          ElevatedButton(
            onPressed: _busy ? null : _submit,
            child: Text(_configured ? '登录' : '设置并登录'),
          ),
      ],
    );
  }
}
