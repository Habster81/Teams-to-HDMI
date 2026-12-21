# Building Teams-to-HDMIOutput-Tool / Entwickler-Notizen

[Back to the README](../README.md)

## Aufbau

* `src/device/` – **virtuelles Gerät** `TeamsHdmiOutputDevice.dll`: COM-Server, der die
  DeckLink-Schnittstellen (SDK 12.x) für die Wiedergabe implementiert. Teams lädt ihn wie den
  Blackmagic-Treiber (`CoCreateInstance(CLSID_CDeckLinkIterator)`). Kein Qt, statische C-Runtime.
  Bilder und Ton gehen über Shared Memory (`src/common/SharedProtocol.h`, Speicher wird erst bei
  Bedarf belegt) an das Programm. Jeder Aufruf von Teams wird protokolliert
  (`%ProgramData%\Teams-to-HDMIOutput-Tool\logs`).
* `src/app/output/` – Ausgabe: pro HDMI-Ausgang ein Thread mit randlosem Vollbildfenster auf dem
  gewählten Monitor (Direct3D 11, Flip-Model, V-Sync), Umwandlung UYVY/v210/BGRA/ARGB im Shader
  oder auf der CPU (Lastausgleich), Mischer (Schnitt/Mix), feste Tonquelle mit Ersatzquelle
  (`AudioSource.h`), Ton über WASAPI, Eingang «Active Speaker (NDI)» (`Ndi.cpp`, lädt die NDI
  Runtime zur Laufzeit), Ressourcenanzeige (`ResourceMonitor.cpp`).
* `src/app/ui/` – Qt-6-Oberfläche: bis 8 HDMI-Ausgänge mit bis zu 10 Teams-Eingängen, Status,
  Presets, Einstellungen (Sprache DE/EN, Autostart, Tray, Diagnose-Log, Fernsteuerung),
  Update-Prüfung, Versionsarchiv, Support.
* `src/app/api/` – REST API (HTTP, Port 8765) für Fernsteuerung und Bitfocus Companion.
* `companion-module-teams-hdmi-output/` – Bitfocus-Companion-Modul (Node, `npm run package`
  erzeugt die `.tgz`, die `build.cmd` ins Release übernimmt).
* `installer/` – Inno Setup 7 (DE/EN, Lizenzseite, Startmenü/Desktop wählbar, registriert die DLL).
* `web/Teams-to-HDMIOutput-Tool/` – `index.php` (Versionsarchiv, `?action=latest` für die
  Update-Prüfung, Download-Zähler, Handbuch DE/EN mit Screenshots), `icon.png`.
* `third_party/` – DeckLink-Schnittstellendefinitionen, NDI-SDK-Header (MIT).
* `tests/` – `test_device.cpp` lädt die DLL direkt und spielt einen kurzen Clip ab wie Teams;
  `test_api.cpp` (REST API), `test_resources.cpp`, `test_ndi.cpp`. Laufen bei `build.cmd` mit
  (ctest), ohne Fenster.

## Neue Version erstellen (Windows 10/11)

Benötigt: Qt 6 (MinGW-Kit mit den Qt-Tools, oder msvc2022_64 mit Visual Studio Build Tools 2022),
CMake, Ninja, Inno Setup 7. Für das Companion-Modul zusätzlich Node.js 22 / npm.

1. Version in `CMakeLists.txt` erhöhen (`project(TeamsToHdmiOutputTool VERSION x.y.z)`) und in
   `installer/Teams-to-HDMIOutput-Tool.iss` (`AppVersion`).
2. In `RELEASE_NOTES.txt` einen Abschnitt `## x.y.z (Datum)` mit `[de]` und `[en]` ergänzen.
3. Optional das Companion-Modul packen: im Ordner `companion-module-teams-hdmi-output`
   `npm run package`.
4. `build.cmd` doppelklicken. Ergebnis in `releases\<version>\`
   (`Teams-to-HDMIOutput-Tool-<version>.exe`, `RELEASE_NOTES.txt`, `latest.json`, Companion-Modul).
   Ältere Release-Ordner und Arbeitsordner werden gelöscht (`-KeepOld` behält sie). Die
   Handbuch-Screenshots in `web\Teams-to-HDMIOutput-Tool\manual\` (main/settings) werden dabei neu
   erstellt (`-SkipScreenshots` lässt das aus).
5. `releases\<version>\` nach `habster.ch/Teams-to-HDMIOutput-Tool/releases/` hochladen,
   `web/Teams-to-HDMIOutput-Tool/` nach `habster.ch/Teams-to-HDMIOutput-Tool/` (bei Änderungen).
   `donate-url.txt` liegt eine Ebene höher (`habster.ch/donate-url.txt`).

Programm-Optionen: `--minimized` (Autostart), `--lang de|en`, `--no-update-check`,
`--screenshot <datei>`, `--screenshot-settings <datei>`.

Diagnose: Registry `HKLM\Software\Teams-to-HDMIOutput-Tool` `ApiVersion` (DWORD, gemeldete
Treiberversion, Standard 0x0E040100 = 14.4.1) und `ModelName` (String, Standard "Virtual HDMI Output")
lassen sich zum Testen ändern. NDI-Messung: `thdmi_ndi_tests` mit `THDMI_NDI_LOOPBACK=1` sendet und
empfängt ein 1080p-Testbild auf diesem Computer (öffnet einen Netzwerk-Port).

## Lizenzen im Quellcode

* Teams-to-HDMIOutput-Tool: Freeware, © 2026 Reto Haberthür, siehe `LICENSE.txt` (im Installer als
  `installer/License.rtf`; bei Änderungen beide Dateien anpassen).
* Qt 6: nur die LGPL-Module Core, Gui, Widgets, Network, dynamisch gelinkt.
* DeckLink-Schnittstellendefinitionen (`third_party/decklink`): Lizenz von Blackmagic Design, siehe
  `THIRD_PARTY_NOTICES.txt`. Kein Blackmagic-Treiber nötig. Ist Blackmagic Desktop Video
  installiert, reicht die DLL dessen echte Geräte an Teams durch und ergänzt die virtuellen Ausgänge
  (Originalpfad in `HKLM\Software\Habster\Teams-to-HDMIOutput-Tool\Chain`, bei der Deinstallation
  wiederhergestellt). Nach einem Desktop-Video-Update im Programm «Virtuelles Gerät reaktivieren»
  klicken.
* NDI-SDK-Header (`third_party/ndi`): MIT-Lizenz der Header, siehe `third_party/ndi/LICENSE.txt`.
  Die NDI Runtime wird nicht mitgeliefert.
