import 'dart:typed_data';
import 'store.dart';

List<CanFrame> parseWdc1(Uint8List bytes, String Function(int) busFor) {
  if (bytes.length < 8 || bytes[0] != 0x57 || bytes[1] != 0x44) return const [];
  final count = bytes[3];
  final out = <CanFrame>[];
  var offset = 8;
  for (var i = 0; i < count && offset + 24 <= bytes.length; i++) {
    final channel = bytes[offset];
    final frameType = bytes[offset + 1];
    final flags = bytes[offset + 2];
    final dlc = bytes[offset + 3];
    final canId = bytes[offset + 4] |
        (bytes[offset + 5] << 8) |
        (bytes[offset + 6] << 16) |
        (bytes[offset + 7] << 24);
    var timestamp = 0;
    for (var b = 0; b < 8; b++) {
      timestamp |= bytes[offset + 8 + b] << (8 * b);
    }
    final data = Uint8List.fromList(
      bytes.sublist(offset + 16, offset + 16 + (dlc > 8 ? 8 : dlc)),
    );
    out.add(CanFrame(
      channel: channel,
      extended: frameType & 0x01 != 0,
      rtr: flags & 0x01 != 0,
      canId: canId,
      dlc: dlc,
      timestampUs: timestamp,
      data: data,
      receivedAt: DateTime.now(),
      bus: busFor(channel),
    ));
    offset += 24;
  }
  return out;
}
