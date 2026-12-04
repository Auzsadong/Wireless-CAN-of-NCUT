import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:archive/archive.dart';
import 'package:http/http.dart' as http;
import 'package:path_provider/path_provider.dart';

import 'curves.dart';
import 'settings.dart';
import 'store.dart';

class WcnHeader {
  final int flags;
  final int recordSize;
  final int startUptimeUs;
  final int startUnixS;
  const WcnHeader(this.flags, this.recordSize, this.startUptimeUs, this.startUnixS);
}

class EpochFrame {
  final CanFrame frame;
  final double epoch;
  const EpochFrame(this.frame, this.epoch);
}

class WcnParser {
  final BytesBuilder _buffer = BytesBuilder();
  WcnHeader? header;
  bool footer = false;
  String? error;
  int? _firstRecordUs;

  List<EpochFrame> feed(Uint8List chunk) {
    _buffer.add(chunk);
    final bytes = _buffer.toBytes();
    _buffer.clear();
    var offset = 0;
    final out = <EpochFrame>[];
    if (header == null) {
      if (bytes.length < 64) {
        _buffer.add(bytes);
        return out;
      }
      if (String.fromCharCodes(bytes.sublist(0, 4)) != 'WCAN') {
        error = 'invalid WCAN header';
        return out;
      }
      final version = bytes[4];
      final headerSize = bytes[5];
      final recordSize = bytes[12] | (bytes[13] << 8);
      var uptime = 0;
      var unix = 0;
      for (var i = 0; i < 8; i++) {
        uptime |= bytes[16 + i] << (8 * i);
        unix |= bytes[24 + i] << (8 * i);
      }
      if (version != 1 || headerSize < 64 || recordSize != 24) {
        error = 'unsupported WCN version';
        return out;
      }
      header = WcnHeader(bytes[6] | (bytes[7] << 8), recordSize, uptime, unix);
      offset = headerSize;
    }
    while (offset + 24 <= bytes.length) {
      final raw = bytes.sublist(offset, offset + 24);
      if (raw[0] == 0x57 && raw[1] == 0x45) { footer = true; break; }
      final channel = raw[0];
      final frameType = raw[1];
      final flags = raw[2];
      final dlc = raw[3];
      var id = 0;
      var ts = 0;
      for (var i = 0; i < 4; i++) id |= raw[4 + i] << (8 * i);
      for (var i = 0; i < 8; i++) ts |= raw[8 + i] << (8 * i);
      _firstRecordUs ??= ts;
      final epoch = header!.startUnixS + (ts - _firstRecordUs!) / 1000000.0;
      out.add(EpochFrame(
        CanFrame(
          channel: channel,
          extended: frameType & 1 != 0,
          rtr: flags & 1 != 0,
          canId: id,
          dlc: dlc,
          timestampUs: ts,
          data: Uint8List.fromList(raw.sublist(16, 16 + (dlc > 8 ? 8 : dlc))),
          receivedAt: DateTime.now(),
          bus: '',
        ),
        epoch,
      ));
      offset += 24;
    }
    if (offset < bytes.length) _buffer.add(bytes.sublist(offset));
    return out;
  }
}

class BoardApi {
  final AppSettings settings;
  final http.Client _client = http.Client();
  BoardApi(this.settings);
  String get base => settings.httpBase;

  Future<List<String>> folders() async {
    final response = await _client.get(Uri.parse('$base/api/sd/folders')).timeout(const Duration(seconds: 12));
    final list = _jsonList(response.body, 'folders');
    return list.map((e) => (e['name'] ?? '').toString()).where((e) => e.isNotEmpty).toList();
  }

  Future<List<Map<String, dynamic>>> files(String folder) async {
    final uri = Uri.parse('$base/api/sd/files').replace(queryParameters: {'folder': folder});
    final response = await _client.get(uri).timeout(const Duration(seconds: 12));
    return _jsonList(response.body, 'files');
  }

  Future<Uint8List> batch(List<String> names) async {
    final response = await _client.post(
      Uri.parse('$base/api/sd/download_batch'),
      headers: {'Content-Type': 'application/x-www-form-urlencoded'},
      body: names.map((e) => 'name=${Uri.encodeQueryComponent(e)}').join('&'),
    ).timeout(const Duration(minutes: 3));
    if (response.statusCode != 200) {
      throw HttpException('HTTP ${response.statusCode}: ${response.body}');
    }
    return response.bodyBytes;
  }

  List<Map<String, dynamic>> _jsonList(String body, String key) {
    final decoded = _jsonDecode(body);
    final list = decoded[key];
    if (list is! List) return [];
    return list.map((e) => Map<String, dynamic>.from(e as Map)).toList();
  }

  dynamic _jsonDecode(String body) {
    try {
      return const JsonDecoder().convert(body);
    } catch (_) {
      return <String, dynamic>{};
    }
  }
}

class HistorySample {
  final double epoch;
  final Map<String, double> values;
  const HistorySample(this.epoch, this.values);
}

class HistoryResult {
  final List<HistorySample> samples;
  final double minTime;
  final double maxTime;
  final int frames;
  final int files;
  final List<String> errors;
  final String savedZip;
  const HistoryResult({
    required this.samples,
    required this.minTime,
    required this.maxTime,
    required this.frames,
    required this.files,
    required this.errors,
    required this.savedZip,
  });
}

Future<HistoryResult> importHistory({
  required BoardApi api,
  required AppSettings settings,
  required List<String> names,
  required void Function(int done, int total, String detail) onProgress,
}) async {
  final sorted = [...names]..sort();
  final samples = <HistorySample>[];
  final errors = <String>[];
  var frames = 0;
  var fileCount = 0;
  var minTime = double.infinity;
  var maxTime = double.negativeInfinity;
  double? wallOffset;
  var lastAligned = double.negativeInfinity;
  var lastSample = double.negativeInfinity;
  final series = curatedSeries(settings);
  final store = SignalStore();
  final zipBytes = <int>[];
  final dir = await getApplicationDocumentsDirectory();
  final historyDir = Directory('${dir.path}/history');
  if (!await historyDir.exists()) await historyDir.create(recursive: true);
  final zipPath = '${historyDir.path}/wcan_${DateTime.now().millisecondsSinceEpoch}.zip';

  for (var batchStart = 0; batchStart < sorted.length; batchStart += 128) {
    final batch = sorted.sublist(batchStart, (batchStart + 128).clamp(0, sorted.length));
    onProgress(batchStart, sorted.length, 'ZIP ${batchStart + 1}-${batchStart + batch.length}');
    try {
      final bytes = await api.batch(batch);
      zipBytes.addAll(bytes);
      final zip = ZipDecoder().decodeBytes(bytes, verify: false);
      for (final entry in zip.files) {
        if (!entry.isFile) continue;
        final parser = WcnParser();
        final content = Uint8List.fromList((entry.content as List).cast<int>());
        for (final item in parser.feed(content)) {
          final rawEpoch = item.frame.timestampUs / 1000000.0;
          double aligned;
          if (wallOffset == null) {
            wallOffset = item.epoch - rawEpoch;
            aligned = item.epoch;
          } else {
            aligned = wallOffset + rawEpoch;
            if (aligned < lastAligned - 1.0) {
              wallOffset = item.epoch - rawEpoch;
              aligned = item.epoch;
            }
          }
          lastAligned = aligned;
          minTime = aligned < minTime ? aligned : minTime;
          maxTime = aligned > maxTime ? aligned : maxTime;
          store.ingest(CanFrame(
            channel: item.frame.channel,
            extended: item.frame.extended,
            rtr: item.frame.rtr,
            canId: item.frame.canId,
            dlc: item.frame.dlc,
            timestampUs: item.frame.timestampUs,
            data: item.frame.data,
            receivedAt: DateTime.now(),
            bus: settings.busFor(item.frame.channel),
          ));
          frames++;
          if (aligned - lastSample >= 0.5) {
            final values = <String, double>{};
            for (final curve in series) {
              final value = curve.value(store, settings);
              if (value != null) values[curve.key] = value;
            }
            if (values.isNotEmpty) samples.add(HistorySample(aligned, values));
            lastSample = aligned;
          }
        }
        fileCount++;
        onProgress(fileCount, sorted.length, entry.name.split('/').last);
        if (parser.error != null) errors.add('${entry.name}: ${parser.error}');
      }
    } catch (error) {
      errors.add('batch ${batchStart ~/ 128 + 1}: $error');
    }
  }
  await File(zipPath).writeAsBytes(Uint8List.fromList(zipBytes));
  samples.sort((a, b) => a.epoch.compareTo(b.epoch));
  return HistoryResult(
    samples: samples,
    minTime: minTime.isFinite ? minTime : 0,
    maxTime: maxTime.isFinite ? maxTime : 0,
    frames: frames,
    files: fileCount,
    errors: errors,
    savedZip: zipPath,
  );
}
