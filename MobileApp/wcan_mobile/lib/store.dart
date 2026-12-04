import 'dart:collection';
import 'dart:typed_data';

import 'protocol.dart';

class CanFrame {
  final int channel;
  final bool extended;
  final bool rtr;
  final int canId;
  final int dlc;
  final int timestampUs;
  final Uint8List data;
  final DateTime receivedAt;
  final String bus;

  CanFrame({
    required this.channel,
    required this.extended,
    required this.rtr,
    required this.canId,
    required this.dlc,
    required this.timestampUs,
    required this.data,
    required this.receivedAt,
    required this.bus,
  });

  String get idText =>
      '0x${canId.toRadixString(16).padLeft(extended ? 8 : 3, '0').toUpperCase()}';
  String get dataText =>
      data.map((v) => v.toRadixString(16).padLeft(2, '0').toUpperCase()).join(' ');
}

class SignalField {
  final String name;
  final String value;
  final String bus;
  final int canId;
  final DateTime updatedAt;
  const SignalField(this.name, this.value, this.bus, this.canId, this.updatedAt);

  double? get number {
    final match = RegExp(r'[-+]?\d+(?:\.\d+)?').firstMatch(value);
    if (match == null) return null;
    return double.tryParse(match.group(0)!);
  }
}

class SignalStore {
  final Map<String, SignalField> fields = {};
  final Map<int, double> cells = {};
  final LinkedHashMap<String, double> temperatures = LinkedHashMap();
  final List<CanFrame> rawFrames = [];
  int totalFrames = 0;
  int webDrops = 0;
  int seqGaps = 0;
  DateTime? lastFrameAt;

  void ingest(CanFrame frame) {
    totalFrames++;
    lastFrameAt = frame.receivedAt;
    for (final value in decodeFrame(frame.bus, frame.canId, frame.extended, frame.data)) {
      final key = '${frame.bus}:${frame.canId.toRadixString(16)}:${value.name}';
      fields[key] = SignalField(value.name, value.value, frame.bus, frame.canId, frame.receivedAt);
      if (value.name.startsWith('C') && frame.bus == 'NW') {
        final index = int.tryParse(value.name.substring(1));
        final number = SignalField(value.name, value.value, frame.bus, frame.canId, frame.receivedAt).number;
        if (index != null && number != null) cells[index] = number;
      }
      if (value.name.contains('温度') && frame.bus == 'NW' && value.name.startsWith('B')) {
        final n = SignalField(value.name, value.value, frame.bus, frame.canId, frame.receivedAt).number;
        if (n != null) temperatures[value.name] = n;
      }
    }
    rawFrames.add(frame);
    if (rawFrames.length > 2000) rawFrames.removeRange(0, rawFrames.length - 2000);
  }

  SignalField? get(String bus, int canId, String name) =>
      fields['$bus:${canId.toRadixString(16)}:$name'];

  String? text(String bus, int canId, String name) =>
      get(bus, canId, name)?.value;

  double? number(String bus, int canId, String name) =>
      get(bus, canId, name)?.number;

  double? cellMin() => cells.isEmpty ? null : cells.values.reduce((a, b) => a < b ? a : b);
  double? cellMax() => cells.isEmpty ? null : cells.values.reduce((a, b) => a > b ? a : b);

  List<SignalField> numericFields() {
    final result = <SignalField>[];
    for (final field in fields.values) {
      if (field.number != null) result.add(field);
    }
    result.sort((a, b) {
      final bus = a.bus.compareTo(b.bus);
      if (bus != 0) return bus;
      final id = a.canId.compareTo(b.canId);
      if (id != 0) return id;
      return a.name.compareTo(b.name);
    });
    return result;
  }

  int get ageMs => lastFrameAt == null
      ? 999999
      : DateTime.now().difference(lastFrameAt!).inMilliseconds;
}

class RefSignal {
  final String key;
  final String label;
  final String unit;
  final String bus;
  final int canId;
  final String name;
  final bool derived;
  final bool digital;

  const RefSignal({
    required this.key,
    required this.label,
    required this.unit,
    this.bus = '',
    this.canId = 0,
    this.name = '',
    this.derived = false,
    this.digital = false,
  });
}
