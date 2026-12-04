import 'package:flutter/material.dart';

class WcanColors {
  static const bg = Color(0xFF07111B);
  static const panel = Color(0xFF0D1A27);
  static const panelAlt = Color(0xFF122235);
  static const line = Color(0xFF1D344A);
  static const text = Color(0xFFE6F0F8);
  static const muted = Color(0xFF8CA3B8);
  static const dim = Color(0xFF5D7489);
  static const accent = Color(0xFF39E0C2);
  static const blue = Color(0xFF69BFF2);
  static const amber = Color(0xFFF4BC64);
  static const red = Color(0xFFF07780);
  static const violet = Color(0xFFD49BFF);
  static const palette = [
    Color(0xFF39E0C2), Color(0xFF69BFF2), Color(0xFFF4BC64),
    Color(0xFFF07780), Color(0xFFA7E8FF), Color(0xFFD49BFF),
    Color(0xFF70D6A0), Color(0xFFFF9D7A), Color(0xFF7CE0C4),
    Color(0xFFF0C674),
  ];
}

ThemeData buildTheme() {
  final scheme = ColorScheme.fromSeed(
    seedColor: WcanColors.accent,
    brightness: Brightness.dark,
    surface: WcanColors.panel,
  );
  return ThemeData(
    brightness: Brightness.dark,
    colorScheme: scheme.copyWith(
      primary: WcanColors.accent,
      surface: WcanColors.panel,
      onSurface: WcanColors.text,
      error: WcanColors.red,
    ),
    scaffoldBackgroundColor: WcanColors.bg,
    fontFamily: 'Roboto',
    useMaterial3: true,
    appBarTheme: const AppBarTheme(
      backgroundColor: WcanColors.bg,
      foregroundColor: WcanColors.text,
      elevation: 0,
    ),
    navigationBarTheme: NavigationBarThemeData(
      backgroundColor: WcanColors.panel,
      indicatorColor: WcanColors.accent.withOpacity(0.18),
      labelTextStyle: WidgetStatePropertyAll(
        const TextStyle(fontSize: 11, color: WcanColors.muted),
      ),
    ),
    cardTheme: CardThemeData(
      color: WcanColors.panel,
      elevation: 0,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(12),
        side: const BorderSide(color: WcanColors.line),
      ),
      margin: EdgeInsets.zero,
    ),
    inputDecorationTheme: InputDecorationTheme(
      filled: true,
      fillColor: WcanColors.panelAlt,
      border: OutlineInputBorder(
        borderRadius: BorderRadius.circular(8),
        borderSide: const BorderSide(color: WcanColors.line),
      ),
      enabledBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(8),
        borderSide: const BorderSide(color: WcanColors.line),
      ),
      focusedBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(8),
        borderSide: const BorderSide(color: WcanColors.accent),
      ),
      labelStyle: const TextStyle(color: WcanColors.muted),
    ),
    dividerColor: WcanColors.line,
    textTheme: const TextTheme(
      bodyMedium: TextStyle(color: WcanColors.text, fontSize: 13),
      bodySmall: TextStyle(color: WcanColors.muted, fontSize: 11),
      titleMedium: TextStyle(
        color: WcanColors.text,
        fontSize: 15,
        fontWeight: FontWeight.w600,
      ),
    ),
  );
}

class Panel extends StatelessWidget {
  final Widget child;
  final EdgeInsets padding;
  const Panel({super.key, required this.child, this.padding = const EdgeInsets.all(12)});

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: padding,
      decoration: BoxDecoration(
        color: WcanColors.panel,
        borderRadius: BorderRadius.circular(12),
        border: Border.all(color: WcanColors.line),
      ),
      child: child,
    );
  }
}

class TinyLabel extends StatelessWidget {
  final String text;
  const TinyLabel(this.text, {super.key});
  @override
  Widget build(BuildContext context) => Text(
        text,
        maxLines: 1,
        overflow: TextOverflow.ellipsis,
        style: const TextStyle(color: WcanColors.muted, fontSize: 11),
      );
}
