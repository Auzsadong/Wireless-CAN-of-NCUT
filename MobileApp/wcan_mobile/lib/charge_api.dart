import 'dart:convert';

import 'package:http/http.dart' as http;

class ChargeApi {
  final String base;
  String? _token;
  ChargeApi(this.base);

  bool get loggedIn => _token != null;

  Future<String?> login(String password) async {
    final response = await http.post(
      Uri.parse('$base/api/auth/login'),
      headers: {'Content-Type': 'application/x-www-form-urlencoded'},
      body: 'password=${Uri.encodeQueryComponent(password)}',
    ).timeout(const Duration(seconds: 8));
    final payload = _json(response.body);
    if (response.statusCode == 200 && payload['token'] != null) {
      _token = payload['token'].toString();
      return null;
    }
    return payload['error']?.toString() ?? 'HTTP ${response.statusCode}';
  }

  Future<String?> setCharging(bool on) async {
    if (_token == null) return '需要管理员登录';
    final bytes = <int>[0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, on ? 0x11 : 0x00];
    final body = {
      'channel': '2',
      'id': '0x99',
      'ext': '0',
      'rtr': '0',
      'dlc': '8',
      'data': bytes.map((e) => e.toRadixString(16).padLeft(2, '0')).join(),
      'confirm': '1',
    };
    final response = await http.post(
      Uri.parse('$base/api/can/tx'),
      headers: {
        'Content-Type': 'application/x-www-form-urlencoded',
        'Authorization': 'Bearer $_token',
      },
      body: body.entries.map((e) => '${e.key}=${Uri.encodeQueryComponent(e.value)}').join('&'),
    ).timeout(const Duration(seconds: 8));
    final payload = _json(response.body);
    if (response.statusCode == 200 && payload['ok'] == true) {
      return null;
    }
    return payload['error']?.toString() ?? 'HTTP ${response.statusCode}';
  }

  Map<String, dynamic> _json(String body) {
    try {
      final value = jsonDecode(body);
      return value is Map<String, dynamic> ? value : <String, dynamic>{};
    } catch (_) {
      return <String, dynamic>{};
    }
  }
}
