# Übergabe: PTVST 0.2.0

Polyend Tracker als VST3-Plugin. Idee und Plan: `C:\PTVST\PTVST.txt`. Stand: 2026-12-18, Schritt 3 fertig.

- Plugin: `C:\PTVST\PTVST.vst3` (Bundle, die DLL liegt in `Contents\x86_64-win\PTVST.vst3`).
- Quellen und alles andere: `C:\PTVST\sources`. Plan und Erledigtes: `sources\ROADMAP.md`.
- Tests: **318 Prüfungen in 7 Gruppen, alles ok**. Build mit **0 Warnungen**.
- Kein Git-Repository: vor größeren Änderungen selbst Kopien anlegen, in `sources\backup\<Datum>_<was>`
  (letzte: `2026-12-18_schritt3`, Stand kurz vor 0.2.0).

## 1. Regeln des Nutzers
- Antworten auf Deutsch, in einfachen Worten. Kommentare im Code, Oberfläche und Log englisch.
- Aufbau wie BlissDaw und PT-Emulator: oben nur, was man zum Starten braucht, alles andere in `sources`.
- Werkzeuge nur aus `sources\toolchain` (nichts installieren).
- Echter Tracker: nie am Bootloader vorbei flashen, nichts auf seiner Karte löschen, erst im Emulator testen.
- **Entscheidungen vom 2026-12-18:** nur VST3 (CLAP vielleicht später), **kostenlos**,
  Klang-Weg (A Emulator, B eigene Engine, C Mischform) wird **erst bei Schritt 5** entschieden.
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
  (UCRT, user32, gdi32, msimg32, ole32, shell32 für den Ordner-Dialog).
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
  lifetime. `files` prüft die Formate direkt (ce_format/project_io sind mit in den Testhost gelinkt).
- `third_party/vst3/vst3_c_api.h`: aus BlissDaw kopiert (SDK 3.8, MIT). `licenses/`: VST3 und CE, werden ins Bundle kopiert.

## 4. Offene Punkte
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
