# Übergabe: PTVST 0.4.0

Polyend Tracker als VST3-Plugin. Idee und Plan: `C:\PTVST\PTVST.txt`. Stand: 2026-12-18, Schritt 4 (Hardware,
VST-Mode) gebaut und im Emulator/Testhost geprüft, am echten Tracker noch nicht.

- Plugin: `C:\PTVST\PTVST.vst3` (Bundle, die DLL liegt in `Contents\x86_64-win\PTVST.vst3`).
- Quellen und alles andere: `C:\PTVST\sources`. Plan und Erledigtes: `sources\ROADMAP.md`.
- Tests: **478 Prüfungen in 11 Gruppen, alles ok**, dazu der Firmware-Test im Emulator (4 Fälle ok).
  Build mit **0 Warnungen**.
- Firmware für den Tracker: `C:\PTVST\Firmware\PolyendTracker_VST_1.2.0b.ptf` (spielt nur der Nutzer auf,
  über das Update-Menü des Trackers).
- Kein Git-Repository: vor größeren Änderungen selbst Kopien anlegen, in `sources\backup\<Datum>_<was>`
  (letzte: `2026-12-18_schritt4_vor_plugin`, Stand 0.2.0 vor den Plugin-Änderungen für Schritt 4).

## 1. Regeln des Nutzers
- Antworten auf Deutsch, in einfachen Worten. Kommentare im Code, Oberfläche und Log englisch.
- Aufbau wie BlissDaw und PT-Emulator: oben nur, was man zum Starten braucht, alles andere in `sources`.
- Werkzeuge nur aus `sources\toolchain` (nichts installieren).
- Echter Tracker: nie am Bootloader vorbei flashen, nichts auf seiner Karte löschen, erst im Emulator testen.
- **Entscheidungen vom 2026-12-18:** nur VST3 (CLAP vielleicht später), **kostenlos**,
  Klang-Weg (A Emulator, B eigene Engine, C Mischform) wird **erst bei Schritt 5** entschieden.
- **Hardware (2026-12-18):** eigene Firmware nur mit „VST-Mode“ (heißt nicht „Panel“), Kopie der CE unter
  `sources\firmware`, **nicht** in die _EP-CE des PT-Emulators einbauen. Tracker nur MIDI-Controller, kein Audio.
  Laufwerk durch Neu-Anmelden des Trackers (MIDI kurz weg), ohne Explorer (AutoPlay-Sperre nur solange PTVST
  läuft, Windows-Einstellungen bleiben). VST-Mode vom Plugin aus an/aus.
- Rechtliches: CE-Lizenz verbietet ein bezahltes Plugin, das den Tracker als Ganzes nachbaut, und
  „Polyend“ in einem kommerziellen Produkt. Werks-Synths (`.psyn`) nur nicht-kommerziell. Deshalb
  heißt das Plugin nur „PTVST“, Hersteller „Cryptic Bliss“, kein Polyend-Logo.

## 2. Bauen und testen
- Bauen: `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\build_windows.ps1` (`-Tests` baut den
  Testhost mit, `-DebugBuild` ohne Optimierung). Übersetzt alle `src\*.cpp` parallel, etwa 10 s.
  Die DAW muss das Plugin dafür entladen haben.
- Testen: `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\test_windows.ps1` (baut vorher;
  `-Nur editor,state`, `-NoBuild`, `-Projekte <Ordner>`). Letzte Zeile muss „N checks, all ok“ sein. Ausgabe:
  `sources\build\test\test.log`, Plugin-Log des Testlaufs `sources\build\test\ptvst.log`,
  Bilder des Fensters `sources\build\test\out\*.png` (1920×1080, 1280×720, 800×480, Cursor, Klick, Playing,
  `editor_project*.png` = echtes Projekt).
- Echte Tracker-Projekte für die Tests: `C:\tracker backup\Projects` (21 Demo-Projekte, Sicherung des
  Nutzers: **nur lesen, nie schreiben**). Fehlt der Ordner, überspringen `files`/`project` diesen Teil.
- Compiler: llvm-mingw (clang 23), C++17, statisch gelinkt; das Plugin braucht nur Windows-DLLs
  (UCRT, user32, gdi32, msimg32, ole32, shell32 für den Ordner-Dialog, winmm für MIDI zum Tracker).
- Offsets der CE-Strukturen wurden mit dem ARM-gcc aus der Toolchain gemessen (kleine `offsetof`-Datei gegen die
  CE-Header, `-I` wie im CE-Makefile, Ergebnis mit `objdump -s -j .rodata`). So bei Formatfragen wieder vorgehen.

## 3. Aufbau
- `src/plugin.cpp`: VST3-Teil. **Eine Komponente** (`Plugin`), die IComponent, IAudioProcessor und
  IEditController zugleich ist (je eine `Face {vtbl, self}`). `getControllerClassId` sagt „keiner“.
  Fabrik mit IPluginFactory2 (Unterkategorie `Instrument|Sampler`). Exporte: `GetPluginFactory`,
  `InitDll`, `ExitDll`, `ptvst_test_info` (Zähler für die Tests, `testhook.h`).
  Klassen-ID `19C837FA-5E3E4537-8B8817F2-E898FC0B` **nie ändern** (sonst finden DAW-Projekte das Plugin nicht).
- `src/instance.h`: Zustand einer Instanz. `Transport` (Atomics, schreibt der Audio-Thread),
  `Project` + `EditorPrefs` unter `lock`, `project_rev` (Editor zeichnet neu), `pattern_length` (Kopie für den Audio-Thread).
- `src/model.h/.cpp`: Pattern wie `strPattern` der CE (16 Spuren × 128 Steps; Note, Instrument,
  2 FX, Volume, Micromove; Länge zählt ab 0). `Project`: alle Patterns (`patterns`, Nummer → Pattern),
  das gezeigte in `pat` (`select_pattern` schreibt es zurück), Song, Tempo, `step_div`, Spurnamen, 48 Instrumente.
  Plugin-Zustand `PTVS` Version 2 (liest auch Version 1; Werte werden beim Laden begrenzt, kaputte Daten
  abgelehnt, nichts geändert).
- `src/ce_format.h/.cpp`: Dateiformate und Anzeige-Texte, aus der CE übernommen (Quelle steht oben in der Datei).
  `read_pattern` (inkl. aller Umrechnungen alter Versionen), `write_pattern` (v6, noch ohne CRC),
  `read_project_file` (Offsets im Namensraum `po`), `read_instrument_file`, `note_text`/`instr_text`/`fx_text`.
- `src/project_io.h/.cpp`: liest einen Projektordner (nur lesen), `LoadReport` sammelt übersprungene Dateien.
  Instrumente: `instrument_NN.mti` und `NN name.pti`; Patterns: `patterns/pattern_NN.mtp`.
- `src/editor.cpp`: Fenster mit GDI, gezeichnet in Fenstergröße. Farben = `patternTrackerColors` aus
  `core/source/Themes.cpp` der CE (Index im Kommentar). Schrift Roboto Mono, sonst Consolas; automatisch
  die größte Größe 15…10 px, bei der alle Spuren passen. Zelle 17 Zeichen „C#4 M01 V100 P-50“.
  Titelzeile mit Knöpfen Open, <, > (`btn_*`, Klick in `on_click`). Öffnen: `open_project` → `pick_folder`
  (IFileOpenDialog mit FOS_PICKFOLDERS; im Test kommt der Ordner aus `PtvstTestInfo::open_dir`, kein Dialog). Passt das Pattern in die Höhe, steht es
  oben (`top = 0`), sonst Cursor/Playhead in der Mitte wie am Tracker. Timer 30 ms zeichnet bei
  Änderung neu. Mindestgröße 480×320, Standard 1520×820.
- Tasten: `on_key(v, vk, ctrl, shift)` für WM_KEYDOWN und `onKeyDown` (VST3-Codes: 6 Esc, 11–14 Pfeile,
  15/16 Bild, Modifier 1 Shift, 4/8 Strg; Zeichen 'o' + Strg = Öffnen, Strg+Bild = Pattern). BlissDaw gibt keine Tasten weiter; `take_focus_from_frame`
  (beim Andocken und im Timer) holt den Fokus, wenn das Rahmenfenster ihn hat und nur PTVST enthält.
- REC: `Instance::rec` (Atomic, nicht im Zustand gespeichert), Esc schaltet. Roter Rahmen `kRed` um Kopf und Raster.
- `src/log.cpp`: `ptvst.log` neben dem Bundle, sonst `%LOCALAPPDATA%\PTVST`; `PTVST_LOG_DIR` überschreibt. Nie aus dem Audio-Thread loggen.
- `tests/host_test.cpp`: lädt die DLL wie eine DAW. Gruppen factory, process, state, editor, files, project,
  link, hardware, lifetime (`hardware` sendet einem echten Tracker nie etwas: ist einer da, klickt es nicht). `files` prüft die Formate direkt (ce_format/project_io sind mit in den Testhost gelinkt).
- `third_party/vst3/vst3_c_api.h`: aus BlissDaw kopiert (SDK 3.8, MIT). `licenses/`: VST3 und CE, werden ins Bundle kopiert.

## 3a. Menü (0.3.1, Wunsch: „wie in BlissDaw“)
- In `src/editor.cpp`, selbst gezeichnet nach dem Vorbild `C:\Blissdaw\sources\src\gui_menu.c`: Titel FILE, EDIT,
  PREFERENCES links in der Titelzeile (`mbar`), Klappmenü in `draw_menu` (zuletzt in `paint`, über allem),
  Einträge aus `build_menu` (`MenuEntry`: Eintrag, Linie, Überschrift, Hinweis; Haken/Radio; grau = `dis`).
  Aktionen `MenuAct` → `menu_action`. Maus: `menu_click` (vor allem anderen in `on_click`), `menu_mouse_move`
  (Hover, Wechsel beim Überfahren der Titel), `SetCapture` solange offen (Klick daneben schließt).
  Tasten: `menu_key` vor `on_key` (Pfeile, Enter/Leertaste, Esc); VST3-Codes 4 = Enter, 7 = Leertaste.
- `build_menu` läuft in `paint` unter `in.lock`: darin nie `in.lock` nehmen (deshalb `has_folder` als Parameter).
- Neu: `reload_project` (Strg + R), `load_folder` (gemeinsam mit „Open“), `open_in_shell` (Explorer/Log).
- `src/settings.*`: globale Einstellungen `settings.ini` (`pad_feedback`, `arrow_repeat`) in `%LOCALAPPDATA%\PTVST`,
  `PTVST_SETTINGS_DIR` überschreibt (die Tests setzen `sources\build\test`).
- Testgruppe `menu` (Titel, Wechsel, Einträge, grau, Esc, Klick daneben, Tasten, Schrift, settings.ini, Reload).

## 3c. Tracker-Fenster (0.4.0, Entscheidung: nachbauen)
- `src/screens.*`: Zeichnen von Instrument Parameters (`draw_params`, Seite 0/1) und Sample Loader (`draw_loader`),
  Datei-Browser wie CE `FileBrowser` kSamplesBrowser (`browse`, `browse_enter`, `browse_up`; Ordner zuerst, nur
  .wav/.pti, ohne versteckte, „.“-Namen und „Workspace“; von „X:\“ geht „/..“ zur Laufwerksliste), `read_wav_info`,
  `file_info`, Wert-Texte (`volume_text`/`send_text` mit den CE-Tabellen aus `src/ce_tables.h`).
- `src/editor_ui.h`: Farben und `fill`/`text`/`frame`, gemeinsam für Editor und Fenster.
- `editor.cpp`: `View::screen` (kScrPattern/kScrParams/kScrLoader), `set_screen`, `screen_key`, `screen_click`,
  `screen_button` (Tracker-Tasten 0–7 unter dem Display), `loader_move/enter/back`, `update_info` (liest die Datei
  nie im Paint). Tracker-Tasten: 22 Pattern, 8 Params (nochmal = Seite wechseln), 13 Sample Load; Encoder im Loader
  bewegt die Auswahl, in Params noch nichts. Menü VIEW (4 Menüs jetzt: mbar[4]).
- Instrument-Dateien: `ce::read_instrument_file(d, n, file_size, ...)` prüft wie `InstrumentFileValidation` und
  übersetzt alte Versionen wie `mtVersionRecovery`. Offsets in `strInstrument` per `arm-none-eabi-g++ -S` aus
  `mtStructs.h` ermittelt (sizeof 372, Datei 392). `project_io`: geladenes Instrument = aktiv, Name ohne „.wav“
  (wie `WorkspaceProjectLoad`). DAW-Zustand jetzt Version 3 (Instrument-Werte, 32 Byte je Instrument).
- Vergleich mit dem echten CE: Karte mit `ptemu-headless --make-card` aus `C:\PT-Emulator\sdcard\content` +
  Projekt als `Workspace` gebaut (in `sources\build\screens\cardtest`), dann Params/Loader-Screenshots.

## 3b. Hardware (Schritt 4)
- Firmware: `sources\firmware\tracker-ce` = CE 1.2.0b aus `C:\PT-Emulator\sources\tracker-ce-main` (dort nichts
  geändert), ohne Build-Ordner. Panel-Modus und Emulator-Befehle (`interfacePanel.cpp`, `interfaceRemote.cpp`)
  entfernt, neu `core/interface/core/interfaceVst.cpp` (Protokoll steht oben in der Datei). Geändert:
  `Platform.h` (`Usb::ClassType::kVst`, Tap mit Index + gedrückt), `Keys.cpp/.h` (Tap bekommt den umgerechneten
  Index: Tasten 0–32 wie `interfaceDefs.h`, Pads 0–47), `ButtonsBaseImpl`, `EncoderImpl.cpp`, `UsbImpl.*`
  (mk66 und imx), `usb_desc.c/.h` (`USB_CFG_VST`, 1209:0008, „PTVST“/„Tracker VST“), `interface.cpp/.h`,
  `interfaceInputs.cpp` (Power beendet), `mtMidi.cpp` (im VST-Mode spielt eingehendes MIDI nichts, Kanal 2 =
  Pad-Lichter), Menü *Config > USB > VST mode* (`configMenu.cpp`, `connfigMenuActions.cpp`).
- Bauen: `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\build_firmware.ps1 [-Clean]` (nur Toolchain,
  etwa 2 min, mit `-Clean` etwa 4 min). Ergebnis in `sources\build\firmware` und `C:\PTVST\Firmware`. Der Name muss
  mit „PolyendTrac“ anfangen, auf „.ptf“ enden und darf höchstens 31 Zeichen haben (Bootloader, Dateifilter der CE).
- Testen: `powershell -ExecutionPolicy Bypass -File C:\PTVST\sources\tests\firmware_test.ps1`
  (`C:\PT-Emulator\ptemu-headless.exe`, je Fall eine Kopie von `C:\PT-Emulator\sources\build\reference\card.vhd`
  in `sources\build\firmware_test`). Fälle: Menü + Taste/Pad/Encoder + Power; Befehle mit Pad-Lichtern und
  Laufwerk; aus; abgelehnt. Der Emulator meldet Pad-Lichter als PWM-Wert (31 → 255, 10 → 33).
- Protokoll kurz: PC → Tracker SysEx `F0 7D 50 56 <cmd> F7` (01 an, 02 aus, 03 Laufwerk auf, 04 zu, 05 Zustand);
  Antwort Kanal 16 CC `0x60+cmd` = Status·8 + Flags (1 VST, 2 Laufwerk, 4 Karte), nach 05 noch CC `0x6F` = 1.
  Antworten als CC statt SysEx, weil der Emulator SysEx der Firmware verschluckt und winmm Kurz-Nachrichten
  einfacher liest. Tracker → PC: Kanal 1 Noten = Tasten, Kanal 2 = Pads, Kanal 3 CC 1 = Encoder (64 + Schritte,
  4 je Raste). PC → Tracker: Kanal 2 Note an = Pad-Licht (Velocity 1–31), Note aus = aus, CC 123 = alle aus.
- Plugin: `src/tracker_link.*` (eine Verbindung für den ganzen Prozess, `acquire`/`release` aus
  `c_initialize`/`c_terminate`). Eigener Thread (MTA) alle 20 ms `step()`: Anschlüsse alle 500 ms suchen,
  „Tracker VST“ öffnen, nach jedem Befehl 01–04 den Anschluss nach 300 ms schließen und frühestens nach 1 s
  wieder öffnen, dann 05 fragen. Der normale Anschluss „Tracker“ wird nur kurz zum Senden von 01 geöffnet.
  Laufwerk: Produkt „Tracker SD“ per `IOCTL_STORAGE_QUERY_PROPERTY`; vor 04/02 `FlushFileBuffers` +
  `FSCTL_LOCK_VOLUME` + `FSCTL_DISMOUNT_VOLUME`, gesperrt bis der Tracker wieder da ist. AutoPlay:
  `IQueryCancelAutoPlay` mit Class-Moniker im ROT, sagt nur für „Tracker SD“-Laufwerke nein.
  `Backend` ist austauschbar: die Testgruppe `link` nimmt einen simulierten Tracker (`FakeTracker` in host_test.cpp).
- Editor: Knöpfe „VST mode“/„Drive“ (`btn_vst`/`btn_drive`), Statuszeile `tracker_text`, Tracker-Tasten in
  `on_tracker` (Pfeile mit Wiederholung, Shift, Rec, Encoder, Pattern + Encoder, Pads leuchten beim Drücken).

## 4. Offene Punkte
- **Schritt 4 nicht am echten Tracker geprüft.** Ungeprüft: die Firmware auf dem Gerät (nur Emulator), die echte
  USB-Neuanmeldung unter Windows und das Wiederverbinden, die AutoPlay-Sperre, Laufwerk sperren/abmelden mit
  echtem Laufwerk, der Name des MIDI-Anschlusses unter Windows (erwartet „Tracker VST“ bzw. „Tracker“), ob
  BlissDaw die Anschlüsse selbst belegt. Der Emulator hat kein Laufwerk (kein SCSI) und zeigt kein SysEx der Firmware.
- Mehrere PTVST-Instanzen teilen sich die Tracker-Ereignisse: der Editor, dessen Timer zuerst läuft, bekommt sie.
- **Noch nie in einer echten DAW geladen.** Nur im eigenen Testhost geprüft. Seit 2026-12-18 nach
  `C:\Program Files\Common Files\VST3\PTVST.vst3` installiert (auf Wunsch des Nutzers). Nach jedem Build
  `sources\install_windows.ps1` (UAC, DAW vorher schließen). Das installierte Plugin loggt nach
  `%LOCALAPPDATA%\PTVST\ptvst.log`. Die BlissDaw.cfg gehört dem Nutzer, nicht selbst ändern.
- Nicht geprüft: Strg+Rad/Strg +/−/Strg+0 (Test kann `GetKeyState` nicht vorgeben), Fokus-Übernahme
  und Esc in BlissDaw selbst (nur im Testhost), Hohe DPI (Schrift wächst mit `GetDpiForWindow`).
- Der Playhead ist wie an der CE ein schwarzer Balken mit weichen Kanten, auf dem fast schwarzen Grund nur schwach zu sehen.
- Der Ordner-Dialog (IFileOpenDialog) und die Fehlermeldung bei falschem Ordner sind nur von Hand zu prüfen,
  der Test umgeht den Dialog.
- Nicht nachgebaut: Mikro-Move/Volume-Ansicht der CE, Song-Ansicht, Tempo des Projekts als Vorgabe (es zählt das DAW-Tempo).
- Kein Beispiel mit 12- oder 16-Spur-Dateien oder Projekt-Version 18 von einem echten Gerät; diese Fälle sind nur mit
  selbst gebauten Dateien getestet.
- `write_pattern` schreibt noch keine CRC (kommt mit Schritt 6, CRC-Verfahren der CE vorher nachsehen).

## 5. Stolpersteine
- In C++ ist `cond ? std::atomic<int> : int` mehrdeutig: Atomic erst in eine lokale Variable lesen.
- `-municode` nicht für die DLL verwenden.
- Testzähler in `ptvst_test_info` werden erst beim Zeichnen gesetzt: im Test erst `pixel_at`/`save_bmp`, dann lesen.
- PowerShell 5.1: `Set-Content` zerstört UTF-8; Dateien mit `[IO.File]::WriteAllText` schreiben.
- In der Pattern-Datei zeigt die CE `fx[1]` in der ersten FX-Spalte und `fx[0]` in der zweiten.
- Alte Projekte (Version ≤ 9) setzen in der CE `padBoardRootNote` auf 24 zurück, bevor Patterns gelesen werden:
  wichtig für die Beat-Slice-Umrechnung von Patterns ≤ v2.
- `PtvstTestInfo` ist zwischen DLL und Testhost geteilt: neue Felder immer hinten anfügen und beide neu bauen.
- Tests dürfen nie einen Dialog öffnen (hängt dann ewig): der Testhost setzt `no_dialogs = 1`, dann zeigt
  `pick_folder` keinen Dialog und `open_in_shell` kein Fenster. Klicks in die Titelzeile treffen Menü/Knöpfe.
- winmm: `midiOutReset` nicht beim Schließen benutzen (schickt „all notes off“ auf allen Kanälen an den Tracker).
- `host_test.exe` linkt `tracker_link.cpp` direkt und hat ein eigenes `logf` (Zeilen in `g_link_log`), kein `log.cpp`.
- Firmware-Bau: die Ausgabe ist riesig; in eine Datei umleiten und nur nach `error:` suchen.
- In der CE haben manche Dateien CRLF, andere LF: beim Ersetzen per Skript beides beachten.
- PowerShell: deutsche Anführungszeichen „…“ gelten dort als Stringgrenzen; Texte damit mit dem Edit-Werkzeug ändern.
# Stand 0.5.0

Die Aufgaben aus `aufgaben.md.txt` sind in `src/editor.cpp`, `src/recorder.*` und `src/project_export.cpp` umgesetzt. Der Export erzeugt Tracker-Ordner, WAV-Samples und einfache WAV-Spuren. Der Renderer unterstützt noch keine Tracker-FX, Hüllkurven oder Schleifen. Der Recorder erhält Audio über den VST-Eingang. ASIO und Wave werden in der DAW geroutet. Direkte Geräteauswahl im Plugin fehlt.

`sources/patcher.ps1` erstellt lokale Pakete und sichert vorhandene Dateien vor dem Kopieren. Es führt keine Paketdateien aus. Für geänderten C++-Code ist ein Build nötig. Vorherige Dateien liegen in `sources/backup/2026-12-20_menu_song_import`.

Offen sind die Prüfung des Exports auf einem echten Tracker, das Audio-Routing in der DAW und die volle Wiedergabe mit Tracker-Effekten. Die installierte Kopie wurde für diesen Stand noch nicht ersetzt.
# Aktueller Stand 0.6.0 · Audio

- `src/audio_engine.*` rendert acht Sample-Spuren und bis zu 16 Live-Noten.
  Die Wiedergabe folgt Position und Tempo der DAW. Im Song-Fenster gilt die Songliste.
- `src/ce_gain.h` enthält die CE-Lautstärketabelle unter der beiliegenden CE-Lizenz.
  `project_export.cpp` lädt WAV/PTI als Stereo-PCM. Der Editor veröffentlicht
  unveränderliche Projektdaten außerhalb des Audiocallbacks.
- Unterstützt sind Tuning, Sample-Grenzen, einfache Schleifen, Panorama, Lautstärke,
  einfache Filter, Bit-Tiefe, Overdrive und Volume/Pan-FX. Das ist noch keine vollständige
  CE-Engine. Hüllkurven, LFOs, Delay/Reverb, weitere FX, Slice/Granular/Wavetable und Synths fehlen.
- Build mit 0 Warnungen. Klang und Routing in einer echten DAW sowie der Vergleich zur CE
  sind noch offen. Sample-Dateien bleiben über Pfade verknüpft.

# Stand 0.6.1

WAV-Import verwendet 0 dB (CE-Index 50). PTI behält seine gespeicherten Werte.
PC-Notentasten spielen das ausgewählte Instrument in allen Zusatzfenstern.
REC schreibt nur im Pattern. Vorherige Dateien liegen in
`sources/backup/2026-12-20_import_volume_keys`.

# Stand 0.7.0

- Standardzoom für neue Instanzen: 18 px. Gespeicherter Zoom bleibt erhalten.
- Doppelklick zentriert Instrumentbalken oder den ausgewählten Sample-Marker.
- Audio: CE-Envelope/LFO-Daten werden aus Instrumentdateien gelesen und im DAW-State
  Version 6 gespeichert. Amp, Pan und Cutoff nutzen vereinfachte ADSR/LFO-Verläufe.
- Stereo-Delay und einfacher Reverb nutzen Instrument-Sends. Resonante Filter und
  zusätzliche Step-FX sind implementiert. Die Effekte sind Annäherungen an die CE.
- Offen bleiben unter anderem Granular/Wavetable, Synths, komplexe FX und Klangvergleich
  in einer DAW. Frühere Dateien liegen unter `sources/backup/2026-12-20_audio_ui_followup`.

# Stand 0.7.1

Filterliste per Maus wählbar, Hoch/Runter folgt der sichtbaren Liste. Filterwerte
werden bei gehaltenen Stimmen aus dem neuen Snapshot übernommen. WAV-Import
setzt Cutoff auf 1.0. Build ohne Warnungen, installiert. DAW-Klangprüfung steht aus.

# Stand 0.7.2

Overdrive, Bit-Tiefe und Sends werden für aktive Stimmen beim neuen Snapshot
aktualisiert. Overdrive und Sends werden kurz geglättet. Leertaste steuert
lokale Wiedergabe ab Cursor/Songposition. Bei laufendem Host wird PTVST stumm
oder wieder hörbar. Lokale Wiedergabe benötigt laufende Audiobearbeitung des Hosts.
Build ohne Warnungen. Vorherige Quellen liegen in
`sources/backup/2026-12-20_live_fx_transport`.


## Stand 0.8.0 · Transport und Audio

- Transport hält die letzte Zeile auch bei einem Rücksprung der DAW beim Stoppen.
  Lokaler Start nutzt den Cursor. Beim Host-Start gilt die Host-Zeit.
- `audio_engine.*` verarbeitet Sample-Slices, vereinfachte Wavetable- und
  Granular-Modi, Gate, Roll, Glide, Slides, Zufallswerte und Akkord-Arpeggios.
- Der VST3-Host kann sieben zusätzliche Stereo-Busse aktivieren. Send-Effekte
  liegen auf Main. MIDI-Spuren senden Noten, Akkorde und Arpeggios mit
  Sample-Offsets. Die MIDI-Kanalwahl nutzt die Instrumentnummer 49–64.
- Der Testhost prüft 494 Fälle. Ein echter DAW-Klang- und Routingtest steht aus.
- CE-Synths und vollständige CE-Klangtreue bleiben offen. Frühere Quellen liegen
  unter `sources/backup/2026-12-20_stop_audio`.
## Stand 0.9.0 · Standalone und Tempo

- Gemeinsame Transportlogik in src/transport.h. Das VST merkt sich das letzte
  gültige Host-Tempo auch bei Stop. Ohne Host-Kontext bleibt Tempo -- sichtbar.
- sources/standalone/main.cpp baut PTVST.exe mit gemeinsamer UI und Audio-Engine.
  WaveOut-Ausgang, optionaler MIDI-Ausgang und Standard-WaveIn für den Recorder.
- Build über sources/build_windows.ps1 erzeugt beide Programme. Der versteckte
  EXE-Test läuft mit --smoke-test. Ohne Audio-Ausgang meldet er einen Fehler.
- Vorherige Quellen liegen in sources/backup/2026-12-20_tempo_standalone.
- DAW-Tempo muss noch in BlissDaw selbst geprüft werden. Der Host muss einen
  gültigen Prozesskontext liefern. ASIO ist in der EXE nicht eingebaut.
## Stand 0.10.0 · Transport und Editor

- `transport.h`: Stop hält die Zeile. Nach erneutem Host-Start wird die
  Host-Position am Start als Ursprung verwendet. Lokaler Start beginnt bei Step 1.
- `editor_tools.*`: F5 Hüllkurven/LFO, F6 Mixer, F7 Performance, F8 Konfiguration.
  Spur-Mute/Solo, Pegel, Panorama und Transposition wirken in `audio_engine.cpp`.
- `editor.cpp`: rechteckige Step-Auswahl mit Shift+Pfeilen, Zwischenablage,
  Undo/Redo für Pattern. Verlauf wird beim Öffnen eines Projekts verworfen.
- State-Version 8 speichert Mixer und Transposition. Ältere States bleiben lesbar.
- Testgruppe `tools` prüft Ansichten, State und Pattern-Befehle. Transport- und
  Audiotests prüfen Neustart und gehaltene Position. Build: 0 Warnungen.
- `build_windows.ps1 -NoStandalone` überspringt das Linken der EXE.
  DAW- und Hardware-Klangprüfung sowie Tracker-Export der neuen Mixerwerte stehen aus.
- Sicherung vor Änderungen: `sources/backup/2026-12-20_transport_editor`.

## Stand 0.10.1 · Hüllkurven, LFO, Stems

- `ce_wavetable_env.h`: Wavetable-Formen der CE (Tabelle entsteht im Konstruktor von `AudioEngine`, nie im
  Audio-Thread). Eigene Formen von der Karte (`/System/Envelopes`) werden nicht geladen.
- `audio_engine.cpp`: `offset()` rechnet wie die CE (Hüllkurve einseitig, LFO um den Wert herum), `update_control()`
  alle 32 Samples für Cutoff und Fine tune, `update_grain()` wirkt von Grain zu Grain.
- Slot 3 hat in `enable` zwei Bits: 1 = Wavetable-Position, 2 = Grain-Länge (`envelope_on`).
- `project_export.cpp`: `update_instrument` schreibt Hüllkurven/LFO. DAW-Zustände vor Version 6 kennen keine,
  dann bleibt die Datei unverändert (`envelopes_known`, Flag `env_edited` = Bit 1 des edited-Bytes im State).
- Testgruppe `engine` (24 Prüfungen), zusammen 570 mit den Rahmenprüfungen je Prozess. Der Testhost linkt die
  Objektdateien des Plugins.
- Offen: normale Hüllkurve (Loop 0) auf Pan und Cutoff rechnet noch anders als die CE. Fine-tune-Hüllkurven
  in Dateien bis Version 2 verwirft auch die CE beim Laden. Stems ohne Mixerwerte, FX und Hüllkurven.
- DAW-Position oder Step 1: entschieden, siehe Stand 0.10.2.
- Sicherung vor den Änderungen: `sources/backup/2026-12-22_huellkurven_stems`.

## Stand 0.10.2 · Wer startet

- Entscheidung des Nutzers (2026-12-22): PTVST unterscheidet, wer startet. DAW-Start = DAW-Position,
  auch nach Stop. Start im PTVST-Fenster (Leertaste) = eigener Lauf ab Step 1. Ersetzt das Verhalten aus
  0.10.0 (`host_restart`/`host_origin_ppq` sind entfernt). Logik in `transport.h`, Tests in `process` und `audio`.
- Sicherung: `sources/backup/2026-12-22_transport`.

## Stand 0.11.0 · Audio-Treiber der EXE

- `standalone/audio_io.*`: ein offenes Gerät, vier Treiberarten; `main.cpp` kennt nur Callbacks und Fensterteile.
- `standalone/asio_host.*`: Kopie aus BlissDaw (`src/asio.*`, 2026-12-22) mit eigener Schnittstellenbeschreibung, ohne
  Steinberg-SDK. Ergänzt: `prepare` vor dem Start, englische Meldungen. BlissDaw selbst blieb unverändert.
- Gemessen an der MOTU M Series: exklusives WASAPI lehnt den Event-Modus ab (E_INVALIDARG) und bietet nur einen
  Ringpuffer mit 32768 Frames, dessen Position in 10-ms-Schritten läuft. Deshalb Timer-Modus mit mindestens 20 ms
  Vorrat (`ahead`). WaveOut braucht etwa 64 ms in der Warteschlange.
- ASIO-Treiber können kurz nach Windows-Audio den Start verweigern: drei Versuche im Abstand von 300 ms.
- EXE-Starttest je Treiber: `--smoke-test --driver=0..3 [--device=<id>] [--buffer=n]` (0 WASAPI, 1 exklusiv, 2 ASIO,
  3 WaveOut). Testgruppe `asio` nutzt einen nachgebauten Treiber. Zusammen 602 Prüfungen.
- Nicht geprüft: Aufnahme mit echtem Signal, Akai-ASIO-Treiber, Abziehen eines Geräts im Betrieb.
- Sicherung: `sources/backup/2026-12-22_audio_treiber`.

## Stand 0.12.0 · F5 bis F8 nach der CE, Icon

- `editor_tools.*` neu: `Field` hat einen `Style` (Button, List, BarV, BarH, Name); `value_at` rechnet Maus in Wert um,
  `set`/`adjust` ändern das Projekt. Zeichenhelfer kommen aus `screens.*` (jetzt öffentlich).
- F7: `Project::perf` (12 Plätze) und `perf_tracks`. `AudioEngine::update_perf` sammelt die Werte je Block, sie werden
  wie in der CE zum Spurwert addiert. Gleiche Effekte schließen sich aus, LP/HP/BP auch untereinander.
  Nicht vorhanden: Sample-Position, Step Repeater, Pattern-Länge/Abspielart, CC-Zeile.
- State bleibt Version 8: Block `PERF` hängt hinten an, ältere Versionen überlesen ihn. Gewählte Zeilen und Spuren
  werden nicht gespeichert.
- Pegel: `AudioEngine::take_level(track)` liefert die Spitze seit der letzten Abfrage (30-ms-Timer, nur im Mixer).
- Icon: `standalone/make_icon.ps1` zeichnet `ptvst.ico`, `ptvst.rc` bindet es samt Versionsangaben ein (windres im Build).
- Zusammen 635 Prüfungen. Nicht geprüft: DAW, Klangvergleich der Performance-Effekte mit einem echten Tracker.
- Sicherung: `sources/backup/2026-12-22_ce_oberflaeche`.

## Stand 0.13.0 · Sample Editor, Sample Playback, restliche F7-Effekte

- `sample_edit.*`: die 17 Effekte ohne Oberfläche (`edit::process`, `map_frame` rechnet Punkte um). Bewusst anders als die CE:
  Normalizer nimmt für beide Kanäle denselben Faktor, Timestretch nutzt die gefundene Überlappung (die CE verliert sie
  durch einen Klammerfehler) und ersetzt nur die Auswahl, Reverse ohne den Versatz um ein Sample, höchstens 5 Minuten.
- `editor_sample.*`: beide F4-Seiten, `editor_painter.h` die gemeinsamen Zeichenhelfer. Bedienung in `editor.cpp`
  (`sample_value`, `sample_action`, `wave_*`). Kein Audio-Thread: Vorschau über `AudioEngine::preview`.
- Bearbeitete Samples: neue Datei in `samples` neben `settings.ini`, `source_path` zeigt darauf. Undo merkt sich Pfad und Punkte
  und gilt nur, solange das Instrument noch diese Datei nutzt.
- `Instrument::playback_edited` (State: Bit 4 im vorhandenen Byte) lässt `update_instrument` Abspielart, Slices, Grain und
  Wavetable in die `.mti` schreiben. Alte `.pti` im Zielordner werden zu `.pti.old`.
- F7: `place` rechnet Position/Ende samt mitgeschobener Schleife, `track_row` Länge und Abspielart, `repeats_` den
  Step Repeater. `ce_playorder.h` ist aus `playModeDefs.h` der CE erzeugt. Auf MIDI-Spuren keine Rolls aus C1 bis C20.
- Offen: CC-Zeile, Modular-Effekte. Nicht geprüft: DAW, Klangvergleich mit einem echten Tracker.
- Tests: 957 Prüfungen. Alle Gruppen außer `asio` liefen auch mit AddressSanitizer (`-fsanitize=address`, liegt in der Toolchain) ohne
  Fund. Vorher gefunden: `make_pti` im Testprogramm schrieb hinter seinen Puffer. Stürzt `host_test.exe` mit c0000374 ab,
  schaltet Windows dafür den Fault Tolerant Heap ein und verdeckt weitere Fehler: dann unter anderem Namen starten.
- Sicherung: `sources/backup/2026-12-22_sample_editor`.

## Stand 0.14.0 · Slice Auto

- `edit::find_slices` nach `mtSliceDetector.cpp`, samt dem 32-Bit-Überlauf der CE in der Varianz. Nicht „reparieren“, sonst findet
  PTVST andere Slices als der Tracker. Abweichend: kein Lesen hinter dem Sample-Ende, zu kurze Samples bekommen einen
  Slice, bei Stereo zählt der Mittelwert der Energie beider Kanäle.
- Verglichen mit dem übersetzten Originalcode an 374 Samples aus dem Backup: 373 gleich, bei einem weicht der letzte Slice ab.
- `SampleView::confirm`: Auto und Evenly fragen vor dem Ersetzen vorhandener Slices (die CE zeigt dafür ein Fenster).
- Tests: 1006 Prüfungen. Sicherung: `sources/backup/2026-12-22_slice_auto`.

## Stand 0.15.0 · Menü der EXE

- Die Windows-Bedienelemente in `standalone/main.cpp` sind weg, der Editor füllt das ganze Fenster. `EditorHost` (`editor.h`)
  liefert dem Editor das Menü AUDIO (`menu_build`), die Aktionen (`menu_action`, per `PostMessage` nach `choose`) und den Audio-Status.
  Im Plugin ist `EditorOwner::host` null: dort gibt es weder AUDIO noch Quit noch die Knöpfe Tempo/PLAY.
- Untermenüs (`kMenuSub`, eine Ebene): `set_sub`, `sub_open`, `draw_menu_level`. `build` und `status` laufen in `paint` unter
  `in.lock`; Gerätelisten liest deshalb nur `refresh` beim Öffnen des Menüs.
- `--smoke-test` klickt sich jetzt durch AUDIO, Tempo und PLAY (`smoke_menu`); `--shots=<Ordner>` speichert Bilder davon (Ordner muss
  da sein, Pfad ohne Leerzeichen). `--device=` nimmt bei ASIO die Klassen-ID `{...}`.
- Geprüft mit WASAPI, WASAPI exklusiv, WaveOut, ASIO (MOTU, Realtek). Der Akai-ASIO-Treiber meldet ohne Gerät „No hardware was found“.
- Nicht geprüft: das sichtbare Fenster von Hand bedient. Die installierte VST3-Kopie wurde nicht ersetzt.
- Sicherung: `sources/backup/2026-12-22_menue_exe`.
- 0.15.1, Wunsch des Nutzers: nie von selbst einen ASIO-Treiber wählen (der erste war Akai, ohne Gerät). Die Treiber stehen einzeln
  unter AUDIO > Driver (`kAsioDriver`). `--smoke-test --driver=2` braucht deshalb `--device={Klassen-ID}`, ohne endet es
  absichtlich mit Fehler. Sicherung: `sources/backup/2026-12-22_asio_auswahl`.
- 0.15.2: Tempofeld breiter, Ziehen (`tempo_press`, 4 px = 1 BPM, Umschalt 0,1); ein Klick ohne Bewegung öffnet die Eingabe erst beim Loslassen. Sicherung: `sources/backup/2026-12-22_tempo_ziehen`.

## Stand 0.16.0 · MIDI-Eingang der EXE

- `standalone/main.cpp`: winmm-Thread → Ring `midi_events` → `play_midi` im Audio-Thread (Noten, Clock, Start/Stop). Für REC geht jede Note
  zusätzlich per `kMidiNote` an `editor_midi_note` (Fenster-Thread). `update_midi_in` öffnet und schließt nach Namen, alle 2 s per Timer.
- `src/midi_clock.h`: Tempo aus 48 Zeitstempeln, Position über leichtes Verbiegen des Tempos (höchstens 4 %), ab einem halben Beat Abstand
  Sprung. `Instance::sync_tempo` geht in `begin_transport` vor `local_tempo`. `take_clock_tempo` schreibt das Tempo ab 0,15 BPM Abweichung ins Projekt.
- Einstellungen in `standalone.ini`, Abschnitt `[midi]` (`input`, `follow`). Vorgabe: aus.
- Geprüft: Testgruppe `midi` (simulierte Clock mit 1 ms Schwankung), EXE-Test mit eingespeisten Nachrichten, Öffnen des MOTU-Eingangs.
  Nicht geprüft: echter Tracker oder Keyboard, Umstecken im Betrieb. Im VST-Plugin schreibt REC weiterhin keine MIDI-Noten der DAW.
- Sicherung: `sources/backup/2026-12-22_midi_eingang`.
- 0.16.1: Tempo ziehen geht auch, wenn das Feld schon zum Tippen offen ist (vorher ohne Wirkung). Sicherung: `sources/backup/2026-12-22_tempo_offen`.

## Stand 0.17.0 · Song-Fenster der CE, DAW-Noten bei REC

- `song_screen.*`: Zeichnen (`songPlayer.cpp`), Belegung, Kopieren und Löschen (`fileManagerSong.cpp`). Bedienung in `editor.cpp`, `song_*`, nach
  `fSongEdit.cpp`. `song::State::place`: Raster, Liste, Tempo. Undo hat einen eigenen Stapel, je Schritt ein Pattern, wie in der CE.
- `Instance::song_mode`: 0 = gezeigtes Pattern, 1 = Song, 2 + n = Eintrag n als Schleife. `AudioEngine::place` rechnet Schritt → Eintrag und Zeile.
  Wechsel im Lauf: `keep_place` (`transport.h`) verschiebt `local_ppq`, damit Pattern und Zeile bleiben und nichts neu anschlägt; bei der DAW geht
  das nicht, dort springt der Song an die DAW-Position. Die MIDI-Clock der EXE wird mitverschoben (`MidiClock::move`).
- `set_screen` ändert den Modus nur im Stillstand. `song_timer` stellt ihn nach dem Stopp ein und lässt das gezeigte Pattern dem Song folgen.
- Leertaste im Song-Fenster startet am gewählten Eintrag (dort ab Schritt 1), in den anderen Fenstern weiterhin ab Schritt 1.
- DAW-Noten: `a_process` → `Instance::queue_note` (ohne Sperre, mit Zeile und Eintrag) → `WM_TIMER` → `record_note`. Noten bis 2 % eines Schritts
  zu früh zählen zum nächsten Schritt, weil Hosts die Position runden. Was ohne offenes Fenster ankommt, wird verworfen.
- Tests: neue Gruppe `song`. Alle Gruppen und fünf EXE-Starttests in Ordnung. Nicht geprüft: echte DAW, Vergleich mit dem Gerät oder
  Emulator, Bedienung von Hand. Die installierte VST3-Kopie wurde nicht ersetzt.
- Sicherung: `sources/backup/2026-12-22_songmodus`.

## Stand 0.18.0 · Pattern-Namen

- `ce_format`: `read_pattern_names`, `write_pattern_names` nach `PatternsMetadata.cpp` (Kopf 16 Bytes, 256 Sätze zu 50 Bytes, Satz 0 frei).
  Beim Speichern bleiben unbekannte Bytes der Originaldatei stehen. `Project::pattern_name` enthält nur benannte Patterns.
- State: Block `PNAM` hinter `PERF`, nur wenn es Namen gibt. Ältere Plugin-Versionen überlesen ihn.
- Eingabe: `begin_name`, `end_name`, `name_key`; Zeichen kommen als `WM_CHAR` oder, wenn der Host sie behält, über `onKeyDown`.
  Umbenennen ist nicht im Undo.
- Geprüft: alle Testgruppen und fünf EXE-Starttests. Nicht geprüft: eine Namensdatei von einem echten Tracker (im Backup liegt keine), echte DAW.
- Sicherung: `sources/backup/2026-12-22_pattern_namen`.

## Stand 0.19.0 · Spuren je Song-Eintrag an/aus

- Wunsch des Nutzers, weicht bewusst von der CE ab: Klick auf einen Block schaltet die Spur an dieser Song-Stelle, ohne REC; Doppelklick
  benennt um, F9 = Song. Noten ändern (Paste, Blöcke löschen, Undo) weiter nur bei REC.
- `Project::song_off`: Bitmaske je Eintrag, darf kürzer als `song` sein, lesen mit `off_at`. Wer `song` ändert, muss sie mitziehen
  (`song_add`, `song_remove`, `song_change_pattern`). State: Block `SOFF` hinter `PNAM`. Ordner: `.ptvst-project`, gilt nur bei gleicher Songliste.
- Engine: `off_` wird je Schritt bestimmt und beendet auch noch klingende Töne. Preview Track ignoriert sie. WAV-Stems beachten sie.
- `song::State::follow`: Die Auswahl läuft mit dem Song mit, bis der Nutzer im Song-Fenster selbst etwas wählt.
- Geprüft: alle Testgruppen, fünf EXE-Starttests. Nicht geprüft: echte DAW, Bedienung von Hand. Installierte VST3-Kopie nicht ersetzt.
- Sicherung: `sources/backup/2026-12-22_song_klick`.

## Stand 0.20.0 · Leere Blöcke und neue Patterns

- `Project::song_off` hat jetzt 32 Bit je Eintrag: unten aus, oben vom Nutzer eingeschaltet (nur Anzeige). `off_at` liefert die unteren,
  `mask_at` alles. `.ptvst-project`: 5 Bytes je Eintrag, die 3 Bytes aus 0.19 werden noch gelesen.
- Patterns, die im Song stehen, aber nicht in `patterns`, gelten überall als leer (Engine `kBlankPattern`, Stems, Export schreibt sie).
  `select_pattern` legt ein unberührtes neues Pattern nicht ab. `next_pattern` ist entfernt, die Titelzeile zählt einfach weiter.
- Freie Zeile: `song::next_number`, Klick in `song_click`.
- Geprüft: alle Testgruppen, fünf EXE-Starttests. Nicht geprüft: echte DAW, Bedienung von Hand. Installierte VST3-Kopie nicht ersetzt.
- Sicherung: `sources/backup/2026-12-22_song_leere_felder`.

## Stand 0.20.1 · Patternwahl im Song-Fenster

- `song_show`: Im Song-Fenster ist das gezeigte Pattern immer das des gewählten Eintrags (`change_pattern` leitet dort auf
  `song_change_pattern` um). Ausnahme: Es läuft ein Pattern, das nicht im Song steht. `song_change_pattern` lässt `song_off` jetzt stehen.
- Geprüft: alle Testgruppen, fünf EXE-Starttests, dazu Knöpfe per Nachricht in der sichtbaren EXE. Nicht geprüft: echte DAW.
- Sicherung: `sources/backup/2026-12-22_song_patternwahl`.

## Stand 0.21.0 · Ungespeicherte Änderungen, Undo im Song

- `Instance::saved` = `project_image` beim letzten Öffnen, Speichern, Neu oder `setState`; `project_changed` vergleicht die Bytes (unabhängig vom
  gezeigten Pattern). `confirm_lost` fragt vor New, Open, Reload und `WM_CLOSE` (`editor_confirm_close`). Im Test antwortet `ask_answer`.
- `song::Undo`: ein Stapel für Patterns und Liste. Vor jeder Änderung der Liste `song::remember` rufen. `Instance::loaded` zählt `setState`,
  danach verwirft `drop_stale_undo` alte Schritte.
- Geprüft: alle Testgruppen, fünf EXE-Starttests, Schließen der sichtbaren EXE mit Dialog. Nicht geprüft: echte DAW, echtes Herunterfahren.
- Sicherung: `sources/backup/2026-12-22_warnung_undo`.

## Stand 0.22.0 (22.12.2026)

- VIEW: "Song mode" (F9) steht direkt unter "Project Config" (F8).
- **Öffnen** zeigt jetzt Dateien: `project.mt` eines Tracker-Projekts, `.mod` oder `.it`. Vorher war es eine reine Ordnerauswahl ohne sichtbare Dateien.
- **Speichern und Export** melden Erfolg und Fehler (Statuszeile, Fenster, Log). Namen werden passend gemacht (höchstens 32 Zeichen, ä wird ae). Ein leerer Ordner als Ziel ist erlaubt. Nach einem Fehler fragt der Dialog erneut.
- Samples und Stems kommen immer in einen eigenen neuen Ordner ("<Projekt> samples", "<Projekt> stems", danach " 2" und so weiter). Noten ohne Sample bleiben im Stem still.
- **FILE > Import file...** und Ziehen auf das Fenster: MOD und IT werden ein neues Projekt, MTP kommt in das erste leere Pattern, PTI, MTI und WAV in den nächsten freien Instrumentenplatz.
- Grenzen beim Import: 8 Sample-Spuren; Arpeggio, Vibrato, Lautstärke-Slides und Sprünge fehlen; komprimierte IT-Samples fehlen; OctaMED (.med), XM und S3M werden nicht gelesen. Tempowechsel stehen als T-Effekt im Pattern, PTVST selbst spielt nur das Starttempo.
- Samples aus Modulen liegen in `%LOCALAPPDATA%\PTVST\samples`, bis das Projekt gespeichert wird.
- Technik: `src\module_import.*` (nach fileManagerImportMod/It.cpp der Firmware), `take_files`/`pick_files`/`save_audio`/`say`/`tell` in `editor.cpp`, Testgruppe `import`, Testhaken `save_path` und `notice`. 977 von 984 MODs aus `C:\tracker backup\Mod` werden gelesen. IT nur mit selbst gebauter Testdatei geprüft. Sicherung: `sources\backup\2026-12-22_import`.
- Offen: Tempo-Effekt (T) in der PTVST-Engine abspielen; IT-Kompression; OctaMED.

## Stand 0.23.0 (22.12.2026)

- **Tempowechsel:** Der Effekt T wirkt jetzt auch in PTVST, wie auf dem Tracker: ab seinem Step, bis die Wiedergabe endet. T mit STP hält nach dem Step an. Der nächste Start beginnt wieder mit dem Projekttempo.
- Er gilt nur, wenn PTVST selbst den Takt vorgibt. In einer DAW oder mit MIDI-Clock bleibt deren Tempo maßgeblich.
- Ein von Hand geändertes Tempo gilt sofort, bis zum nächsten T. Die Titelleiste der EXE zeigt beim Spielen das laufende Tempo.
- Der Stem-Export rechnet die Tempowechsel mit.
- Der MOD/IT-Import schreibt T an jede Stelle, an der das Modul das Tempo setzt (Schritte von 2 BPM). Früher importierte Module dafür neu importieren.
- Ersetzt die Einschränkung "PTVST selbst spielt nur das Starttempo" aus 0.22.0.
- Technik: `AudioEngine::follow_tempo/fx_tempo/position/stopped`, Regeln in `begin_transport`, `ce::tempo_effect`. Sicherung: `sources\backup\2026-12-22_tempowechsel`.

## Stand 0.24.0 (22.12.2026)

- **Mixer:** Neue Projekte starten mit allen Spuren auf 80. Die Skala ist jetzt die des Trackers: 86 = 0 dB, 80 = -2,4 dB, 100 = +6 dB (vorher Prozent, 100 = 0 dB). Alte DAW-Stände und alte PTVST-Projekte werden umgerechnet und bleiben gleich laut.
- Lautstärke und Mute der Spuren 1-8 werden aus `project.mt` gelesen und dort gespeichert. Panorama, Solo und Mute der MIDI-Spuren stehen in `.ptvst-project`. Stems enthalten Lautstärke und Panorama des Mixers.
- **Master-Pegel** in der Titelzeile rechts neben Step: links oben, rechts unten, am Ende je ein Feld, das bei Übersteuerung zwei Sekunden rot bleibt.
- **Save, Save as, Export > Tracker project** fragen nach einer `.mt`-Datei. Aus `Song.mt` wird der Ordner `Song` mit `project.mt`, Patterns, Instrumenten und Samples, weil der Tracker sie so braucht. Fremde Projekte werden nicht überschrieben.
- **FILE > Import** ist ein Untermenü: Module, Pattern, Instrument, Sample, All files.
- Technik: `mixAmpLogValues` in `ce_gain.h`; Marke `MLOG` am Ende des DAW-Standes (fehlt sie, sind die Spurlautstärken Prozent); Block `MIXR` am Ende von `.ptvst-project`; `ce::mixer_volume` rechnet ältere project.mt um; `AudioEngine::take_master`, `draw_master`; `sub_entries`/`kSubImport`. Neue Blöcke im DAW-Stand gehören vor `MLOG`. Sicherung: `sources\backup\2026-12-22_mixer_master`.
- Nicht geprüft: echter Tracker, echte DAW, ausgefüllte Dialoge in der EXE (nur geöffnet und abgebrochen).

## Stand 0.24.1 (22.12.2026)

- **FILE:** Import steht jetzt unter dem Trennstrich, Export direkt darunter und ebenfalls als Untermenü: Project (MT), Samples (WAV), Stems (WAV).
- Technik: `kSubExport` in `sub_entries`. Sicherung: `sources\backup\2026-12-22_export_menu`.

## Stand 0.25.0 (22.12.2026)

- **Steps pro Pattern:** Das Feld "Length" in der Titelzeile ist einstellbar (EXE und VST): anklicken und tippen (1-128), mit gedrückter Maustaste hoch/runter ziehen (Umschalt = 8er-Schritte) oder Mausrad. Feste Werte unter TRACK > Steps per pattern. Gilt für alle 16 Spuren des Patterns. Beim Kürzen bleiben die Noten hinter dem Ende erhalten.
- **Neues Menü TRACK** mit **Song mixdown** (WAV, 44,1 kHz, 16 Bit, stereo): der ganze Song, wie PTVST ihn spielt, mit Mixer, Mute/Solo, Effekten, Tempowechseln und Ausklang. Ohne Song das gezeigte Pattern. Nicht enthalten: Effekte der Performance-Seite und MIDI-Spuren. Übersteuert der Song, sagt PTVST um wie viel dB.
- **FILE > Export > Instruments (PTI):** jedes Instrument als `.pti` in einem neuen Ordner "<Projekt> instruments".
- **EDIT > Preferences** öffnet ein Fenster mit den Seiten Display (Display zoom, Font size), Audio (nur EXE, bisher Menü AUDIO) und General (Tracker-Schalter, Log-Datei). Die Menüs PREFERENCES und AUDIO gibt es nicht mehr.
- **Display zoom** wie in BlissDaw: Automatic (Wert von Windows), 100, 125, 150, 175, 200 %. Er vergrößert alles, soweit die Titelzeile ins Fenster passt, und gilt für EXE und VST. PTVST.exe merkt sich jetzt auch die Schriftgröße.
- PTVST.exe ist bei Windows-Skalierung über 100 % jetzt scharf, vorher zog Windows das Bild groß.
- **Fehler behoben:** Stereo-Samples in `.pti` liegen beim Tracker als "erst alles links, dann alles rechts". PTVST las sie abwechselnd und spielte sie falsch.
- Technik: `draw_prefs/prefs_click/prefs_key`, `host->build(0)` liefert jetzt die Seite Audio; `display_scale`, `settings.ini` mit `display_zoom` und `font_px` (nur EXE); `set_length`; `pti_audio/planar`, `export_instruments`, `export_mixdown` (echte `AudioEngine`, erst `.part`, dann umbenennen); `SetProcessDPIAware` in der EXE. `build_windows.ps1 -ExePath <Datei>` baut die EXE woanders hin, wenn PTVST.exe gerade läuft. Sicherung: `sources\backup\2026-12-22_preferences_track`.
- Nicht geprüft: echter Tracker (auch keine echte Stereo-PTI vorhanden), echte DAW, ausgefüllte Dialoge in der EXE (nur geöffnet und abgebrochen).

## Stand 0.25.1 (23.12.2026)

- **MOD und IT leiser:** Samples aus Modulen kommen mit einem Drittel des Pegels herein. Die Mixer-Regler bleiben auf 80, die Pegelanzeige einer Spur geht damit bis höchstens 80 %, und vier Spuren zusammen übersteuern den Master nicht mehr. Schon gespeicherte Projekte ändern sich nicht; dafür das Modul neu importieren. XM liest PTVST weiterhin nicht.
- **Neues Projekt stoppt die Wiedergabe**, ebenso das Öffnen eines anderen Projekts oder Moduls. Der Cursor steht danach auf Step 1. "Reload project" spielt weiter. Läuft die DAW, bestimmt sie wie bisher.
- Technik: `write_sample` in `module_import.cpp`; Sample-Dateien heißen jetzt `_q01.wav`, damit ältere DAW-Stände ihre Dateien behalten; `stop_for_project` und `keep_cursor` in `editor.cpp`. An 85 MODs gemessen: vorher 75 über 0 dB (bis 3,0), jetzt keins. Bei 8-Kanal-Modulen ist Übersteuern noch möglich, nicht gemessen. Sicherung: `sources\backup\2026-12-23_import_pegel`.
- Nicht geprüft: echte DAW, echter Tracker. Installierte VST3-Kopie nicht ersetzt.

## Stand 0.26.0 (23.12.2026)

- **Karte ohne VST-Mode:** HARDWARE > "Card as drive" geht jetzt auch allein. "VST mode" und "Card as drive" sind unabhängig: Wer den VST-Mode abwählt, behält das Laufwerk, und umgekehrt. Erst wenn beide aus sind, ist der Tracker wieder normal. Ist nur die Karte an, bewirken Tasten, Pads und Drehknopf in PTVST nichts. Es ist keine neue Firmware nötig; der Tracker zeigt dabei weiter "VST mode" auf seinem Display, und Power beendet beides.
- **Play am Tracker** startet und stoppt im VST-Mode die Wiedergabe, wie die Leertaste. Im Song-Fenster spielt Shift + Play nur das Pattern.
- **Schrittweite nach einer Note:** TRACK > Steps after a note (0 bis 16), auch mit Umschalt + Plus/Minus. Gilt für PC-Tastatur und MIDI-Noten bei gestoppter Wiedergabe. Die Statuszeile zeigt sie als "Add". Bleibt gespeichert (für alle Projekte). Am Ende des Patterns bleibt der Cursor stehen.
- Technik: `Status::control` in `tracker_link` (false = nur Karte; die Firmware kennt nur VST-Mode, die Bedienelemente werden verworfen), `card_next` öffnet die Karte nach dem VST-Start, `leave_vst` beendet beides. `Settings::edit_step`. Testhaken `tracker_button`. Wird PTVST bei offener Karte beendet und neu gestartet, zeigt es wieder VST-Mode + Karte. Sicherung: `sources\backup\2026-12-23_card_mode`.
- Nicht geprüft: Kartenmodus und Play am echten Tracker (nur simuliert), echte DAW. Installierte VST3-Kopie nicht ersetzt.

## Stand 0.26.1 (23.12.2026)

- **Tote Verbindung zum Tracker:** PTVST fragt den Tracker jetzt jede Sekunde nach seinem Zustand. Kommt keine Antwort, öffnet es den MIDI-Port neu (nach etwa 3 Sekunden). Ein Klick auf "VST mode" oder "Card as drive" geht dabei nicht verloren.
- **Power am Tracker bei offener Karte:** Aus dem VST-Mode heraus bleibt der Kartenmodus: Das Laufwerk verschwindet für einige Sekunden und kommt von selbst zurück. Noch einmal Power beendet auch die Karte. Nicht drücken, solange der PC auf die Karte schreibt.
- Technik: `ask_state`/`reopen_port`/`deliver` und `power_card`/`card_back` in `tracker_link.cpp`. Anlass: Log vom 23.12., 07:23:59 `sending command 03 failed` bei offenem Port; Windows hatte um 07:23:37 den Treiber neu eingerichtet (gleiche USB-ID 1209:0008 mit und ohne Karte, also wechselnder Treiber). Dass das die Ursache ist, ist wahrscheinlich, nicht bewiesen. Saubere Lösung in der Firmware: eigene USB-ID für VST + Karte, und Power behält die Karte.
- Im Log steht jetzt `the Tracker's controls arrive`, sobald nach dem Öffnen die erste Taste ankommt.
- Nicht geprüft am echten Tracker. Sicherung: `sources\backup\2026-12-23_link_reopen`.

## Stand 0.27.0 (23.12.2026)

- **Fenster mit den Tasten des Trackers umschalten (VST-Mode):** Song, Sample Playback, Sample Editor, Sample Recorder, Performance, Master (öffnet den Mixer) und Config. Params blättert durch Parameters, Effects und Envelopes.
- **Die acht Tasten unter dem Display:** Mixer: Mute, mit Shift Solo, gehalten + Drehknopf = Lautstärke. Performance: Spur an/aus, mit Shift Mute; nochmal Performance = Spuren 9-16. Recorder: 1 = Aufnahme/Stopp, 2 = Speichern; auch Rec startet und stoppt. Envelopes und Config: wählt die Spalte.
- **Pads in Performance:** wie am Tracker, Spalte = Effekt, Reihe = Wert (oberste Reihe = aus). Der Drehknopf ändert danach diesen Wert.
- **Frage beim Beenden (PTVST.exe):** Ist der Tracker noch im VST- oder Kartenmodus, fragt PTVST, ob er zurück in den normalen Modus soll. Ja gibt auch die Karte sauber frei. Ist darauf noch etwas offen, bleibt PTVST offen und sagt es. In der DAW kommt keine Frage.
- Technik: `on_tracker`, `screen_button`, `toggle_track`, `soft_down`/`soft_used` in `editor.cpp`; `Request::kLeave` und `leaving()` in `tracker_link`; `confirm_tracker` in `standalone\main.cpp`. Testhaken `tracker_events`, `tool_value`.
- PTVST hat keine Master-Effektseite (Reverb, Delay, Limiter, EQ) wie die CE, deshalb Master = Mixer.
- Nicht geprüft: echter Tracker; das Fragefenster beim Beenden (nur das Umschalten dahinter ist getestet). Sicherung: `sources\backup\2026-12-23_tracker_tasten`.

## Stand 0.28.0 (23.12.2026)

Die restlichen Tasten des Trackers sind im VST-Mode belegt wie in der CE:

- **Note, Instr, Fx1, Fx2 (Pattern):** wählen die Spalte. Instr gehalten + Pad, Pfeil oder Drehknopf wählt das Instrument (auch in den anderen Fenstern), mit REC bekommt es auch der Step. Fx gehalten + Pad, Pfeil oder Drehknopf wählt den Effekt.
- **Drehknopf mit REC** ändert den Wert unter dem Cursor, mit Shift bei Noten eine Oktave. Ohne REC bewegt er wie bisher den Cursor.
- **Copy** kopiert, **Shift + Copy** fügt ein. Mit gehaltener Note-, Instr- oder Fx-Taste nur diese Spalte, mit gehaltener Pattern-Taste das ganze Pattern. Auch in Song, Performance (Effekt) und Sample Loader (Instrument).
- **Shift + Pfeile** wählen einen Block aus (vorher: 16 Steps bzw. nächste Spur). Pattern gehalten + hoch/runter wechselt das Pattern.
- **Insert** fügt einen leeren Step ein, **Shift + Insert** springt an den Anfang. Im Sample Loader öffnet oder lädt Insert, in Sample Playback setzt es einen Slice.
- **Delete** löscht, was die Spalte zeigt (in der Notenspalte den ganzen Step), **Shift + Delete** nimmt den Step darüber heraus. In Parameters, Effects, Envelopes, Sample Editor und Playback stellt es den Standardwert ein (bei Slices: Slice löschen), im Mixer mit gehaltener Spurtaste Lautstärke 80.
- **File** öffnet das Menü FILE: Pfeile oder Drehknopf wählen, Insert oder die erste Taste unter dem Display bestätigt, Delete oder File schließt.
- Kopieren, Einfügen und Löschen im Pattern gehen wie am Tracker nur mit REC. Strg + Z macht Änderungen im Pattern rückgängig.
- Anders als am Tracker: Delete im Sample Loader löscht kein Instrument, denn beim Speichern müssten dafür Dateien des Projekts verschwinden. Beim Einfügen einer einzelnen Spalte bleibt der Rest des Steps stehen. Die Ansicht für Volume/Micromove (zweimal Note) gibt es noch nicht.
- Technik: `copy_button`, `insert_button`, `delete_button`, `column_button`, `menu_button`, `change_value`, `choose_fx`, `choose_instrument`, `pattern_*`, `repeat_key` in `editor.cpp`; `remember_turn` fasst eine Drehung oder langes Halten zu einem Undo-Schritt zusammen; `ce::fx_min/fx_max/fx_default/fx_at`; `tools::reset`, `playback_reset`; `SampleUndo::whole`. Ein eingefügtes Instrument bekommt eine eigene WAV in `samples` neben den Einstellungen. Testhaken `tracker_hold`.
- Nicht geprüft: echter Tracker, echte DAW. Installierte VST3-Kopie nicht ersetzt. Sicherung: `sources\backup\2026-12-23_restliche_tasten`.

## Stand 0.29.0 (23.12.2026)

- **Pads spielen Noten (VST-Mode):** in allen Fenstern außer Performance, mit dem gewählten Instrument. Unten links ist der tiefste Ton (C3), jede Reihe eine Oktave höher. Tonleiter, Grundton und Anordnung kommen aus dem Projekt, so wie sie am Tracker eingestellt sind. Bei Beat Slice spielt jedes Pad einen Slice.
- **Noten eingeben (REC, gestoppt):** Das Pad schreibt die Note, der Cursor geht um die Schrittweite weiter. Steht dort schon eine Note, bleibt ihr Instrument. In der Instrument-Spalte wählt das Pad das Instrument, in den Fx-Spalten den Wert.
- **Akkord eingeben:** mit Shift + rechts mehrere Spuren auf einem Step auswählen, dann mehrere Pads halten. Der Cursor geht weiter, wenn alle losgelassen sind.
- **Aufnehmen im Lauf (REC + Play, Notenspalte):** Die Note kommt auf den nächstgelegenen Step ab der gewählten Spur, beim Loslassen schreibt PTVST OFF. Mehrere Pads verteilen sich auf die nächsten Spuren. Belegte Steps bleiben stehen, dann nimmt PTVST die nächste freie Spur.
- **Fehler behoben:** Neue Projekte von PTVST hatten eine falsche Pad-Anordnung gespeichert, am Tracker lagen die Noten dadurch falsch auf den Pads. Einmal öffnen und speichern repariert es.
- Technik: `ce::pad_note` (CE `mtPadBoard.cpp`, `scales.h`), `Project::pad_scale/pad_layout/pad_root` (Block `PADS` im State, `project.mt` 272+5..7; beim Speichern bleibt die Datei, wie sie ist, nur 0 in eigenen Projekten wird 11). `press_pad`, `release_pad`, `pad_recorded`, `write_late` in `editor.cpp`; `KeyEvent::pad` und `NoteEvent::pad/on/wait`: Der Audio-Teil bestimmt den nächsten Step, aufgerundete Noten schreibt der Editor erst, wenn der Step vorbei ist, sonst klingen sie doppelt.
- Nicht dabei: Aufnahme von Anschlagstärke und Microtiming, Scharfschalten einzelner Spuren, Pads zeigen die Note des Steps nicht an.
- Nicht geprüft: echter Tracker (auch nicht die Verzögerung beim Spielen), echte DAW. Installierte VST3-Kopie nicht ersetzt. Sicherung: `sources\backup\2026-12-23_pads`.

## Stand 0.30.0 (23.12.2026)

- **Tonleiter für die Pads einstellen:** VIEW > Project Config (F8), Gruppe Project: `Notes scale` (39 Tonleitern wie am Tracker), `Root note` (Grundton) und `Notes layout` (um wie viele Töne die nächste Pad-Reihe höher liegt, 12 = eine Oktave bei Chromatic). Gilt sofort und wird im Projekt gespeichert, der Tracker übernimmt es.
- **Stumme PTI-Instrumente behoben:** Bei vielen Beat-Slice-Dateien steht im Kopf eine etwas zu große Länge. PTVST lud dann das Instrument ohne Klang. Jetzt liest es solche Dateien wie der Tracker.
- **PC-Tastatur bei Beat Slice:** In Oktave 4 spielt die Taste Z (auf deutschen Tastaturen Y) den ersten Slice, die nächsten Tasten die folgenden. Vorher traf sie nur den letzten.
- Hat eine Datei keinen lesbaren Klang, meldet PTVST das beim Laden.
- Technik: `pti_audio` in `project_export.cpp` (Stereo nur bei genau `frames*4` Bytes, sonst Mono, fehlende Werte sind Stille; CE `isPtiFileValid`). `PadScale/PadRoot/PadLayout` in `editor_tools`, `Project::pads_edited` (4. Byte im Block `PADS`): nur dann schreibt Speichern die Werte in `project.mt`. `.ptvst-project` beginnt jetzt mit `PTV2`: Layout 0 ist dort gewollt, bei `PTVS` ist es der alte Fehler und wird 11.
- Bei Projekten mit `project.mt` bis Version 9 kann die Pad-Einstellung nicht in der Datei stehen.
- Geprüft: 142 echte PTIs (Tracker-Backup und Ordner `instruments`) klingen, jeder Slice einzeln; vorher waren von den 72 im Backup 55 stumm. Nicht geprüft: echter Tracker, echte DAW. Installierte VST3-Kopie nicht ersetzt. Sicherung: `sources\backup\2026-12-23_tonleiter_pti`.

## Stand 0.31.0 (23.12.2026)

- **Sample Editor:** Pads und PC-Tastatur spielen den gewählten Bereich (Start bis End) in der Tonhöhe der Taste, egal welcher Play Mode eingestellt ist. Wie am Tracker ohne Filter, Hüllkurven und Effekte des Instruments.
- **Beat Slice von Hand gespielt:** Der Ton beginnt am Slice der Taste und läuft bis zum Ende des Samples weiter, solange du hältst. In Sample Playback wird der gespielte Slice zugleich ausgewählt.
- **Marker:** In Sample Editor und Sample Playback läuft eine Linie (seit 0.31.1 rot) an der Stelle mit, die gerade klingt (bei mehreren Tasten die zuletzt gedrückte, nicht bei Wavetable).
- Noten im Pattern und MIDI aus der DAW enden weiter am nächsten Slice, außer `Play Thru` ist an (Sample Playback, `More`).
- Technik: `struct Live` in `audio_engine.h` (through, from, to) an `KeyEvent` und `AudioEngine::key`; `live_position`, `Voice::raw`; `live_note` in `editor.cpp`; `SampleView::live_at`. CE: `cSampleEditor::noteOnHandle`, `cSamplePlayback::calcPlayProgressValue`.
- Abweichung: Die CE stoppt auch von Hand gespielte Slices, wenn `Play Thru` aus ist. Auf Wunsch des Nutzers anders, weil es sich an seinem Gerät so verhält.
- ERLEDIGT in 0.32.0: PTVST spielte alle Tracker-Noten eine Oktave höher als die CE. `play_memory.cpp` hat `kMiddleNoteIdx = 60`, die Engine rechnet mit 48 (`audio_engine.cpp`, `project_export.cpp`), Beat Slices laufen doppelt so schnell. Bei einer Änderung müssen MOD/XM/IT-Import (+12) und die MIDI-Zuordnung mitgezogen werden, gespeicherte Songs klingen danach tiefer.
- Nicht geprüft: echter Tracker, echte DAW. Sicherung: `sources\backup\2026-12-23_marker_tonhoehe`.

## Stand 0.31.1 (23.12.2026)

- **MIDI-Keyboard im Sample Editor:** spielt jetzt wie Pads und PC-Tastatur ab `Start` bis zum Loslassen (höchstens bis `End`), die Taste bestimmt die Tonhöhe. Vorher kamen dort Slices, meist nur der letzte.
- Bei gestoppter Wiedergabe gilt ein MIDI-Keyboard auch sonst als von Hand gespielt: Beat Slices laufen weiter, solange die Taste gehalten wird. Slice 1 liegt auf MIDI-Note 36. Läuft die Wiedergabe, enden MIDI-Noten wie bisher am nächsten Slice.
- **Farben wie am Tracker:** Start, End und Loop-Punkte sind weiß, die Abspielposition ist rot. Slices bleiben gelb, der gewählte rot.
- Technik: `Instance::editor_part` (Auswahl des Sample Editors für den Audio-Teil, alle 30 ms vom Fenster gesetzt), `a_process` baut daraus `Live`. Die Oktav-Frage aus 0.31.0 ist mit 0.32.0 erledigt. Sicherung: `sources\backup\2026-12-23_midi_farben`.

## Stand 0.31.2 (23.12.2026)

- **Fehler in `PTVST.exe` behoben:** Im Sample Editor spielte jede Taste den letzten Slice. Die Änderungen aus 0.31.0 und 0.31.1 (ab `Start` in der Tonhöhe der Taste, Beat Slice läuft beim Halten weiter) wirkten nur im Plugin, jetzt auch in der EXE.
- **Auch nur in der EXE:** Pads, die bei laufender Wiedergabe im Aufnahmemodus gespielt werden, werden jetzt ins Pattern geschrieben.
- Ursache: `standalone\main.cpp` hat einen eigenen Audio-Callback und gab `KeyEvent::live` und `KeyEvent::pad` nicht weiter. Jetzt benutzen Plugin und EXE gemeinsam `Instance::play_key`, `play_midi` und `record_pad` (`instance.h`). Was eine Taste auslöst, gehört dorthin, nicht in die beiden Callbacks.
- `host_test` prüft nur das Plugin. Die EXE prüft `--smoke-test` (`smoke_play` in `main.cpp`: PC-Tastatur, MIDI, Pad-Aufnahme). Gegenprobe mit dem alten Fehler schlägt fehl, wie sie soll. Sicherung: `sources\backup\2026-12-23_exe_live`.

## Stand 0.32.0 (23.12.2026)

- **Samples spielen eine Oktave tiefer, wie am Tracker:** Ein Sample klingt bei C5 so, wie es aufgenommen ist (vorher bei C4). Gilt für alle Fenster, das Pattern, MIDI und den Export der Spuren als WAV. Notennamen und Projektdateien bleiben gleich.
- **Beat Slices** laufen in Originaltempo statt doppelt so schnell.
- **Wavetable** ist unverändert (A4 = 440 Hz, wie am Tracker).
- **`Preview` in Sample Playback** spielt das Sample wie aufgenommen, also gleich hoch wie bisher.
- **Songs, die in PTVST nach Gehör entstanden sind,** klingen hier jetzt eine Oktave tiefer. Am Tracker klingen sie wie bisher.
- **MOD- und IT-Import:** Neue Importe schreiben die Noten eine Oktave höher und klingen deshalb gleich hoch wie bisher. Vorher importierte Songs bitte neu importieren.
- Technik: `ce::kOriginalNote = 60` (`ce_format.h`), nach `kMiddleNoteIdx` in `play_memory.cpp`; benutzt in `audio_engine.cpp`, `project_export.cpp`, `editor.cpp` (`play_note`). Wavetable rechnet weiter mit 48 = 261,63 Hz, das ist dasselbe wie `kWtExpectedFreqA4` in der CE.
- MOD: C-2 (8287 Hz) wird Note 31. Die CE schreibt beim eigenen MOD-Import Note 19 (`periodToNote - 5`) und spielt solche Songs damit eine Oktave tiefer als am Amiga; PTVST folgt dem Amiga.
- Tests: `hertz` in `grp_engine` misst Sample und Wavetable. Sicherung: `sources\backup\2026-12-23_oktave`.

## Stand 0.33.0 (23.12.2026)

- **Alt halten = Instrumente, AltGr halten = Effekte:** wie die gehaltenen Tasten Instr und Fx1/Fx2 am Tracker. Eine Liste geht auf, Hoch/Runter geht einen Eintrag weiter, Links/Rechts zwölf. Beim Loslassen wird der Eintrag übernommen.
- **AltGr** (nur im Pattern) nimmt Fx 1, oder Fx 2, wenn der Cursor schon dort steht. Mit `1` und `2` wechselt die Liste die Spalte. `- - None` löscht den Effekt.
- **Alt** geht in allen Fenstern. Auf den Spuren ab 9 zeigt die Liste die 16 MIDI-Kanäle.
- Ins Pattern geschrieben wird nur mit REC, auch in alle markierten Steps. Ohne REC wird nur gewählt. Ein Instrument auf einem leeren Step setzt dort C5, wie am Tracker.
- Mausrad und Klick wählen auch. `Esc` bricht ab. Kurzes Antippen und Alt+Tab ändern nichts.
- Technik: `View::Pick`, `pick_open/close/key`, `draw_pick` in `editor.cpp`; schreibt mit `choose_fx` und `choose_instrument` wie die Tracker-Tasten. AltGr = VK_MENU mit Extended-Bit. Alt wird nicht an Windows weitergegeben (sonst Fenstermenü). Kommt das Loslassen nicht an, schließt der Timer die Liste. CE: `interfacePopups.cpp`, `cPatternEditor::cancelPopups`.
- Abweichung von der CE: Antippen ohne Auswahl schreibt nichts, Fx wirkt auch auf eine Markierung. Sicherung: `sources\backup\2026-12-23_alt_listen`.

## Stand 0.33.1 (23.12.2026)

- Die Listen von Alt und AltGr zeigen unten keine Hinweistexte mehr.

## Stand 0.34.0 (23.12.2026)

- **Fill** wie am Tracker: im Pattern mit REC `Strg+F`, EDIT > Fill... oder am Tracker die vierte Taste unter dem Bildschirm. Füllt die Markierung, ohne Markierung die ganze Spur.
  - Where?: Note, No Note, Fx, No Fx, Random (Prozent), Each (jeder n-te Step), Euclidean (Anzahl gleichmäßig verteilt). Fill Type: Constant, From-To, Random. Bei Noten dazu die Tonleiter, bei Fx der Effekt.
  - Links/Rechts Spalte, Hoch/Runter Wert, `1`-`4` Noten/Instrumente/Fx 1/Fx 2, `Enter` füllt, `Esc` bricht ab. Maus und Mausrad gehen auch. Ein Fill ist ein Undo-Schritt.
- **Step** oben neben Length: so viele Schritte geht der Cursor nach einer Note weiter (0-16). Klicken und tippen, ziehen, Mausrad oder Umschalt und `+`/`-`.
- **Am Tracker** im Pattern: Taste 1, 2 oder 3 unter dem Bildschirm halten und drehen ändert Pattern, Length oder Step.
- Die Statusleiste zeigt nur noch den Zustand des Trackers und Meldungen. Oktave und Instrument stehen oben. Die Position heißt oben jetzt `Row`.
- Technik: Regeln in `src\pattern_fill.h` (`pfill::apply`), Fenster `View::Fill`, `fill_*` und `draw_fill` in `editor.cpp`; `soft_turn` für gehaltene Tasten. Unterschiede zur CE: ohne Markierung ganze Spur (CE: nur ein Step), Random in Prozent statt 1-128, kein Fill für Micro-move und Volume. Sicherung: `sources\backup\2026-12-23_fill`.

## Stand 0.35.0 (23.12.2026)

- **Fill auch für Micro-move und Volume:** Tasten `5` und `6` im Fill-Fenster oder die Reiter anklicken. Werte 0 bis 100. "Fx" und "No Fx" bei Where? heißt dort: Step hat schon einen Wert oder noch keinen.
- **Fill geht ohne REC**, `Strg+Z` auch.
- **Ansicht Micro-move und Volume:** `Strg+M`, VIEW > Micro-move and Volume, oder am Tracker `Note` noch einmal drücken, wenn der Cursor schon in der Notenspalte steht. Die beiden Fx-Spalten zeigen dann `m` und `V`. Mit REC ändern Rad, Pads und Delete am Tracker diese Werte.
- **Micro-move ist jetzt zu hören**, auch als Effekt `m`: die Note kommt später, bis fast einen ganzen Step. Gilt auch für MIDI, Song-Mixdown und Stems.
- **Volume pro Step wie am Tracker:** ersetzt die Lautstärke des Instruments und gilt bis zur nächsten Note, auch auf Steps ohne Note. Vorher wurde es dazugerechnet und galt nur einen Step.
- Technik: `ce::micromove_delay`, `AudioEngine::late_` und `Voice::step_gain`, `View::mic_view`, `fill_kind` (4 = Micro-move, 5 = Volume), Stems `fire`. Abweichung: höchstens 47/48 Step (CE 48/48). Nicht umgesetzt: MIDI-Versatz eines Instruments. Sicherung: `sources\backup\2026-12-23_micromove`.

## Stand 0.36.0 (23.12.2026)

- **Micro-move und Volume mit der PC-Tastatur:** Ansicht mit `Strg+M`, REC an, Cursor in die Spalte `m` oder `V`. Zahl tippen (0-100, auch Nummernblock), `Enter` geht weiter (um Step, mindestens einen). `+`/`-` ändert um 1. `Entf` löscht und geht weiter, die Rücktaste löscht nur. Alles gilt auch für eine Markierung.
- **Fill** steht jetzt ganz oben im Menü VIEW statt in EDIT und geht von jedem Fenster aus. `Strg+F` geht weiter im Pattern.
- Im Menü TRACK ist die Erklärung unten weg.

## Stand 0.37.0 (23.12.2026)

- **Werte der Effekte mit der PC-Tastatur:** mit REC in der Spalte Fx 1 oder Fx 2 tippen, was der Step zeigen soll, z. B. `120` bei Tempo oder `-20` bei Panning. `Enter`, `+`/`-`, `Entf` und Rücktaste wie bei Micro-move und Volume.
- Brüche ohne Strich: `13` ist 1/3. Hüllkurven (`w`, `y`) und MIDI Chord nehmen auch `A` bis `F`. Ein Roll behält beim Tippen seine Art. Sonderwerte ohne Zahl (z. B. Chance GL oder 1:2) gehen mit `+`/`-`.
- Ein Step ohne Effekt bekommt den zuletzt benutzten. In einer Markierung ändern sich nur Steps, die schon einen Effekt haben.
- `Entf` mit Markierung löscht in den Spalten Fx 1 und Fx 2 nur noch diese Spalte und braucht REC, wie am Tracker. In den Spalten Note und Instrument löscht es weiter ganze Steps.
- Technik: `ce::fx_typed` sucht den Wert zum getippten Text, `value_key` in `editor.cpp`. Sicherung: `sources\backup\2026-12-23_fx_tastatur`.
