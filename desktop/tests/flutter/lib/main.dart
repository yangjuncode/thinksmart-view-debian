// SPDX-License-Identifier: GPL-3.0-or-later
import 'package:flutter/widgets.dart';

import 'package:flutter/services.dart';

void main() {
  WidgetsFlutterBinding.ensureInitialized();
  final navigator = GlobalKey<NavigatorState>();
  const MethodChannel('org.thinksmart.Navigation')
      .setMethodCallHandler((call) async {
        final state = navigator.currentState;
        if (state == null || call.method != 'Back') return 'unsupported';
        return await state.maybePop() ? 'handled' : 'at-root';
      });
  runApp(
    WidgetsApp(
      navigatorKey: navigator,
      color: const Color(0xff00cc66),
      onGenerateRoute: (_) => PageRouteBuilder<void>(
        pageBuilder: (context, _, _) => GestureDetector(
          onTap: () => Navigator.of(context).push(
            PageRouteBuilder<void>(
              pageBuilder: (context, _, _) => GestureDetector(
                onTap: () => Navigator.pop(context),
                child: const ColoredBox(color: Color(0xffcc0066)),
              ),
            ),
          ),
          child: const ColoredBox(color: Color(0xff00cc66)),
        ),
      ),
    ),
  );
}
