import 'package:shared_preferences/shared_preferences.dart';

class AppSettings {
  static const defaultHost = String.fromEnvironment('WCAN_HOST', defaultValue: '192.168.4.1');
  String host;
  String can1Bus;
  String can2Bus;
  double gearRatio;
  double tireCircumferenceM;
  double batteryMinV;
  double batteryMaxV;
  double cellMinV;
  double cellMaxV;

  AppSettings({
    this.host = defaultHost,
    this.can1Bus = 'ZC',
    this.can2Bus = 'NW',
    this.gearRatio = 8.0,
    this.tireCircumferenceM = 1.9,
    this.batteryMinV = 360,
    this.batteryMaxV = 400,
    this.cellMinV = 3.2,
    this.cellMaxV = 4.2,
  });

  String get wsUrl => host.startsWith('ws://') || host.startsWith('wss://')
      ? host
      : 'ws://$host/ws';
  String get httpBase => host.startsWith('http://') || host.startsWith('https://')
      ? host.replaceAll(RegExp(r'/$'), '')
      : 'http://${host.split('/').first}';
  String busFor(int channel) => channel == 2 ? can2Bus : can1Bus;

  static Future<AppSettings> load() async {
    final p = await SharedPreferences.getInstance();
    return AppSettings(
      host: p.getString('host') ?? defaultHost,
      can1Bus: p.getString('can1Bus') ?? 'ZC',
      can2Bus: p.getString('can2Bus') ?? 'NW',
      gearRatio: p.getDouble('gearRatio') ?? 8.0,
      tireCircumferenceM: p.getDouble('tireCirc') ?? 1.9,
      batteryMinV: p.getDouble('batMin') ?? 360,
      batteryMaxV: p.getDouble('batMax') ?? 400,
      cellMinV: p.getDouble('cellMin') ?? 3.2,
      cellMaxV: p.getDouble('cellMax') ?? 4.2,
    );
  }

  Future<void> save() async {
    final p = await SharedPreferences.getInstance();
    await p.setString('host', host);
    await p.setString('can1Bus', can1Bus);
    await p.setString('can2Bus', can2Bus);
    await p.setDouble('gearRatio', gearRatio);
    await p.setDouble('tireCirc', tireCircumferenceM);
    await p.setDouble('batMin', batteryMinV);
    await p.setDouble('batMax', batteryMaxV);
    await p.setDouble('cellMin', cellMinV);
    await p.setDouble('cellMax', cellMaxV);
  }
}
