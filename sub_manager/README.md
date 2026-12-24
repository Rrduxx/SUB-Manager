# SubGHz Manager (Flipper Zero)

Dateimanager fuer .sub-Dateien in /ext/subghz.
Aktionen pro Datei (OK druecken): Kopieren, Ausschneiden, Duplizieren, Umbenennen, Loeschen.
Einfuegen: Oben in der Liste erscheint "[Einfuegen: ...]", sobald etwas in der Zwischenablage ist.
Navigation in Unterordnern moeglich, Zurueck = eine Ebene hoch / App beenden.

Bauen:
  pip install ufbt
  cd sub_manager && ufbt          # erzeugt dist/sub_manager.fap
  ufbt launch                     # Flipper per USB: installieren + starten
Oder die .fap nach /ext/apps/Sub-GHz/ auf die SD-Karte kopieren.
