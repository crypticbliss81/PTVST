# PTVST Roadmap

## Stand 0.5.0

- Maussteuerung für Instrumente, Loader und Songliste, größere Schrift in Zusatzfenstern.
- Sample Editor mit Wellenform und vier Markern. WAV/PTI per Drag and Drop.
- Songliste bearbeiten, Projekt speichern und exportieren, Samples als WAV exportieren.
- Aufnahme über den Stereo-Eingang der DAW. Hardwaregeräte werden in der DAW geroutet.
- Einfacher Offline-Export der Sample-Spuren. Tracker-FX, Hüllkurven und Schleifen fehlen noch.
- Lokale Dateipakete mit `patcher.ps1`. Export auf echter Karte und Audio-Routing in DAWs sind offen.

Plan aus `C:\PTVST\PTVST.txt`, Abschnitt 5.

## Erledigt
- **Schritt 1 (2026-12-18):** Entscheidungen des Nutzers: Format VST3 (CLAP vielleicht später),
  kostenlos (CE-Lizenz erlaubt das, MIT-Hinweis liegt bei), Klang-Weg A/B/C erst bei Schritt 5.
- **Schritt 2 (2026-12-18), Version 0.1.0:** leeres Plugin.
  - VST3 mit der C-Schnittstelle aus dem SDK 3.8 (MIT), eine Komponente mit eingebautem Controller.
  - Busse: Stereo-Ausgang (still), MIDI rein, MIDI raus. Kategorie „Instrument|Sampler“.
  - Transport: Tempo, Start/Stopp und Position vom Host, Step = floor(Viertel × 4) mod Pattern-Länge.
  - Fenster: alle 16 Spuren nebeneinander (Note, Instrument, FX1, FX2), Farben der CE, Größe frei,
    Schrift passt sich an (11–15 px), dann seitlich blättern. Cursor mit Tasten, Maus, Rad.
  - Zustand im DAW-Projekt (Pattern, Fenstergröße, Zoom).
  - Log `ptvst.log` mit `.old`, Testhost mit 5 Gruppen.

- **Nachtrag 2026-12-18 (Wunsch des Nutzers):** Esc = REC-Modus (roter Rahmen um Spurköpfe und Raster,
  „REC“ in der Titelzeile, nicht gespeichert). Pfeiltasten ohne Klick: Fokus aus dem leeren Rahmenfenster
  des Hosts (`take_focus_from_frame`), Tasten auch über `IPlugView::onKeyDown`.

- **Schritt 3 (2026-12-18), Version 0.2.0:** Tracker-Projekt lesen und anzeigen (nur lesen).
  - Ordner mit „Open“/Strg+O wählen; `project.mt` (Tempo, Song, Spurnamen, Spurzahl, Raster-Teiler),
    `instruments/*.mti|*.pti` (Name, Wiedergabe-Art), `patterns/pattern_NN.mtp` (alle Versionen 1–6, 8/12/16 Spuren).
  - Umrechnungen wie die CE: v5→v6, Volume-FX (1117→1118, 1300→1302), Beat-Slice-Noten (v≤2),
    MIDI-Spuren leeren (v≤4), Spurzahl; Projekt-Versionen 1–18 (alte Werte zurückgesetzt wie in der CE).
  - Anzeige wie der Pattern-Editor der CE: FX-Buchstabe + Wert-Text (`makeFxValLabelWithAlgin`), erste
    FX-Spalte zeigt `fx[1]`, Instrument 01–48 / M01–M16 / S1–S3, OFF/CUT/FAD.
  - Pattern-Wechsel mit „<“ „>“ und Strg+Bild; Zustand `PTVS` Version 2 speichert das ganze Projekt.
  - Tests: Gruppen `files` (Formate, alle 21 Beispielprojekte, v4-Dateien Byte für Byte) und `project`.

- **Schritt 4 (2026-12-18), Version 0.3.0:** Hardware. Wunsch des Nutzers: eigener „VST-Mode“ statt
  Emulator-Panel, Tracker nur als MIDI-Controller (kein Audio), Laufwerk per Knopf auf/zu ohne Explorer,
  VST-Mode vom Plugin aus an/aus. Entscheidungen: eigene Firmware (nicht in die _EP-CE), Laufwerk durch
  Neu-Anmelden.
  - Firmware `sources\firmware\tracker-ce` (Kopie der CE 1.2.0b aus dem PT-Emulator, ohne Panel-Modus und
    Emulator-Befehle), Bau `build_firmware.ps1` → `Firmware\PolyendTracker_VST_1.2.0b.ptf`.
    USB 1209:0008 „Tracker VST“, Protokoll in `core/interface/core/interfaceVst.cpp`.
  - Plugin `src/tracker_link.*`: winmm, AutoPlay-Sperre (IQueryCancelAutoPlay im ROT), Laufwerk vor
    dem Zurückgeben sperren und abmelden, Wiederverbinden nach jedem Neu-Anmelden.
  - Tests: `tests\firmware_test.ps1` (Emulator, 4 Fälle), Gruppen `link` (simulierter Tracker), `hardware`.

- **Nachtrag 2026-12-18, Version 0.3.1 (Wunsch des Nutzers):** Menü wie in BlissDaw mit FILE, EDIT,
  PREFERENCES, selbst gezeichnet (Großbuchstaben-Titel, Klappmenü mit Schatten, gelbe Haken, Tasten rechts).
  Globale Einstellungen `settings.ini` (`src/settings.*`). Testgruppe `menu`.

- **Nachtrag 2026-12-18, Version 0.4.0 (Wunsch des Nutzers: „die anderen Fenster“):** Entscheidung: Fenster
  **nachbauen** (nicht den Emulator einbetten), Klang-Frage bleibt bei Schritt 5. Zuerst Instrument Parameters
  (Seite 1 + 2) und Sample Loader, nur anzeigen. `src/screens.*`, `src/editor_ui.h`, `src/ce_tables.h`;
  Instrument-Dateien ganz gelesen (Offsets mit arm-none-eabi-g++ ermittelt), Testgruppe `screens`
  (Werte von Instrument 5 aus „Isobutane - Fifuci“ mit dem Emulator verglichen).
- **Offen bei den Fenstern:** Sample Editor (Wellenform, Marker), Envelopes/Automation-Seite der Instrumente,
  Song, Mixer, Performance, Config; Werte ändern (Schritt 6), Vorhören/Import (Schritt 5/6).

## Offen
- **Schritt 4, Rest:** am echten Tracker prüfen (Nutzer spielt die Firmware auf). Tasten-Belegung mit
  dem Nutzer abstimmen; Pads/Encoder für REC-Eingabe kommen mit Schritt 6.
- **Schritt 5:** Abspielen synchron zur DAW. Vorher Klang-Weg A/B/C mit dem Nutzer entscheiden.
  Multi-Out je Spur, MIDI-Spuren als MIDI an die DAW.
- **Schritt 6:** Bearbeiten, als Tracker-Projekt speichern, über den USB-Storage-Modus aufs Gerät.

## Ideen (nicht zugesagt)
- Song-Ansicht (Reihenfolge der Patterns) und Abspielen im Song-Modus.
- Mikro-Move/Volume-Ansicht wie an der CE („m…“, „V…“).
- Eigene Größe per Ziehen im Fenster für Hosts ohne Größenänderung.
- REC-Modus: Noten mit PC-Tastatur und Pads eingeben (kommt mit Schritt 4/6).
- Getrennte Klassen für Prozessor und Controller, falls eine DAW Einzelkomponenten nicht mag.
- CLAP.
# Stand 0.6.0

- Erste portable Sample-Engine für den Stereo-Ausgang. Die DAW steuert Tempo und Position.
- Pattern- und Song-Wiedergabe, Live-Vorschau, Tuning, Sample-Grenzen, Schleifen,
  Lautstärke, Panorama, einfache Filter, Bit-Tiefe, Overdrive und Volume/Pan-FX.
- Offen bleiben vollständige CE-Hüllkurven, LFOs, Delay/Reverb, weitere FX und
  Slice-, Granular-, Wavetable- und Synth-Wiedergabe. Klangvergleich mit der CE steht aus.

# Stand 0.7.0

- 18 px Standardschrift und Zentrierung per Doppelklick.
- Audio: vereinfachte CE-Hüllkurven und LFOs, resonante Filter, Delay/Reverb und
  zusätzliche Step-FX.
- Offen bleiben vollständiger CE-Klangvergleich, Granular/Wavetable, Synths und
  komplexe Sequencer-FX.


# Stand 0.8.0

- Stoppen per Host oder PTVST hält die letzte Position. Lokale Wiedergabe startet
  wieder am Cursor. Beim erneuten Start des Hosts gilt dessen Zeitposition.
- Sample-Slices verwenden gespeicherte Marker. Wavetable und Granular laufen
  in einer portablen, vereinfachten Umsetzung.
- Weitere Step-FX für Gate, Roll, Glide, Slides, Zufallswerte und Akkord-Arpeggios.
- Acht Stereo-Ausgänge, davon sieben optional. MIDI-Spuren senden Noten und Akkorde
  an den Host. Nicht aktivierte Audio-Ausgänge bleiben auf Main.
- Offen bleiben CE-Synths, vollständige Effekt- und Modulationsgleichheit sowie
  Klangvergleich und Routing in einer echten DAW.
- Testhost mit 494 erfolgreichen Prüfungen, darunter Stoppposition, Audio und MIDI.
# Stand 0.9.0

- VST fordert Tempo, musikalische Position und Transportstatus über
  IProcessContextRequirements an. Gültiges Host-Tempo gilt auch im Stoppzustand.
- PTVST.exe nutzt Editor, Transport und Audio-Engine gemeinsam mit dem VST.
  Windows WaveOut bietet Audio-Auswahl, der MIDI-Ausgang ist optional.
  Sample-Aufnahme nutzt den Windows-Standardeingang.
- Verdeckter Starttest mit --smoke-test prüft Fenster, Audio, 120 BPM und Stop.
## Stand 0.10.0

- Stop hält die Position. Erneuter Start beginnt bei Step 1. Die DAW-Zeit
  wird während der Wiedergabe relativ zum Neustart ausgewertet.
- F5–F8 öffnen Hüllkurven/LFO, Mixer, Performance und Projektkonfiguration.
  Mixer und Transposition wirken auf die Wiedergabe und werden im State gespeichert.
- Pattern-Auswahl, Kopieren, Schneiden, Einfügen und Undo/Redo sind verfügbar.
- Offen bleiben vollständige CE-Editor- und Klanggleichheit, weitere Step-Felder
  sowie der Test in einer echten DAW. Mixer-/Performance-Werte liegen im
  PTVST-State; ihr Export ins Tracker-Projektformat ist noch offen.

## Stand 0.10.1

- Hüllkurven/LFO: alle vier Loop-Arten, Grain- und Fine-tune-Ziele, Speichern in Instrument-Dateien.
- Stem-Pegel wie bei der Wiedergabe.

## Stand 0.10.2 · Wer startet

- Entscheidung des Nutzers (2026-12-22): PTVST unterscheidet, wer startet. DAW-Start = DAW-Position,
  auch nach Stop. Start im PTVST-Fenster (Leertaste) = eigener Lauf ab Step 1. Ersetzt das Verhalten aus
  0.10.0 (`host_restart`/`host_origin_ppq` sind entfernt). Logik in `transport.h`, Tests in `process` und `audio`.
- Sicherung: `sources/backup/2026-12-22_transport`.

## Stand 0.11.0

- EXE: WASAPI (geteilt und exklusiv), ASIO und WaveOut.

## Stand 0.12.0

- F5 bis F8 im Aufbau der CE, Performance-Effekte in der Engine, Pegelanzeigen im Mixer, Icon für die EXE.
- Offen: Sample-Position, Step Repeater und Pattern-Effekte der Performance-Seite. (Erledigt in 0.13.0.)

## Stand 0.13.0

- Sample Editor mit 17 Effekten und Sample Playback nach der CE, die sechs fehlenden Performance-Effekte.
- Slice Auto seit 0.14.0.
- Offen: CC-Zeile und Modular-Effekte; Test in einer echten DAW, Klangvergleich mit einem echten Tracker.

## Stand 0.15.0

- EXE: Audio-Auswahl als Menü AUDIO mit Untermenüs, Tempo und Play in der Titelzeile.

## Stand 0.17.0

- Song-Fenster nach der CE (Raster, Liste, Tempo, Loop/Continue, Preview Track). REC schreibt MIDI-Noten der DAW.
- Offen: Pattern-Namen (`patternsMetadata` der CE) lesen, zeigen und speichern.

## Stand 0.18.0

- Pattern-Namen lesen, zeigen, ändern und speichern. Damit ist der offene Punkt aus 0.17.0 erledigt.

## Stand 0.19.0

- Song: Spuren je Eintrag an/aus per Klick, Bearbeiten ohne REC, F9, Umbenennen per Doppelklick.
- Offen: ausgeschaltete Spuren beim Speichern für den Tracker als eigene Patterns ausschreiben.

## Stand 0.20.0

- Song: Blöcke ohne Noten schaltbar, freie Zeile zum Anhängen, Patternwahl auch auf leere Patterns.

## Stand 0.20.1

- Offen: Warnung vor dem Schließen und bei „Open“ mit ungespeicherten Änderungen (EXE); Undo für die Song-Liste und die an/aus-Blöcke;
  ausgeschaltete Spuren für den Tracker als eigene Patterns ausschreiben; Test in einer echten DAW.

## Stand 0.21.0

- Erledigt aus 0.20.1: Frage bei ungespeicherten Änderungen, Undo/Redo für Song-Liste und Blöcke.
- Offen: ausgeschaltete Spuren für den Tracker als eigene Patterns ausschreiben; Test in einer echten DAW.

## Stand 0.22.0 (22.12.2026)

- VIEW: "Song mode" (F9) steht direkt unter "Project Config" (F8).
- **Öffnen** zeigt jetzt Dateien: `project.mt` eines Tracker-Projekts, `.mod` oder `.it`. Vorher war es eine reine Ordnerauswahl ohne sichtbare Dateien.
- **Speichern und Export** melden Erfolg und Fehler (Statuszeile, Fenster, Log). Namen werden passend gemacht (höchstens 32 Zeichen, ä wird ae). Ein leerer Ordner als Ziel ist erlaubt. Nach einem Fehler fragt der Dialog erneut.
- Samples und Stems kommen immer in einen eigenen neuen Ordner ("<Projekt> samples", "<Projekt> stems", danach " 2" und so weiter). Noten ohne Sample bleiben im Stem still.
- **FILE > Import file...** und Ziehen auf das Fenster: MOD und IT werden ein neues Projekt, MTP kommt in das erste leere Pattern, PTI, MTI und WAV in den nächsten freien Instrumentenplatz.
- Grenzen beim Import: 8 Sample-Spuren; Arpeggio, Vibrato, Lautstärke-Slides und Sprünge fehlen; komprimierte IT-Samples fehlen; OctaMED (.med), XM und S3M werden nicht gelesen. Tempowechsel stehen als T-Effekt im Pattern, PTVST selbst spielt nur das Starttempo.
- Samples aus Modulen liegen in `%LOCALAPPDATA%\PTVST\samples`, bis das Projekt gespeichert wird.

## Stand 0.23.0 (22.12.2026)

- **Tempowechsel:** Der Effekt T wirkt jetzt auch in PTVST, wie auf dem Tracker: ab seinem Step, bis die Wiedergabe endet. T mit STP hält nach dem Step an. Der nächste Start beginnt wieder mit dem Projekttempo.
- Er gilt nur, wenn PTVST selbst den Takt vorgibt. In einer DAW oder mit MIDI-Clock bleibt deren Tempo maßgeblich.
- Ein von Hand geändertes Tempo gilt sofort, bis zum nächsten T. Die Titelleiste der EXE zeigt beim Spielen das laufende Tempo.
- Der Stem-Export rechnet die Tempowechsel mit.
- Der MOD/IT-Import schreibt T an jede Stelle, an der das Modul das Tempo setzt (Schritte von 2 BPM). Früher importierte Module dafür neu importieren.
- Ersetzt die Einschränkung "PTVST selbst spielt nur das Starttempo" aus 0.22.0.

## Stand 0.24.0 (22.12.2026)

- **Mixer:** Neue Projekte starten mit allen Spuren auf 80. Die Skala ist jetzt die des Trackers: 86 = 0 dB, 80 = -2,4 dB, 100 = +6 dB (vorher Prozent, 100 = 0 dB). Alte DAW-Stände und alte PTVST-Projekte werden umgerechnet und bleiben gleich laut.
- Lautstärke und Mute der Spuren 1-8 werden aus `project.mt` gelesen und dort gespeichert. Panorama, Solo und Mute der MIDI-Spuren stehen in `.ptvst-project`. Stems enthalten Lautstärke und Panorama des Mixers.
- **Master-Pegel** in der Titelzeile rechts neben Step: links oben, rechts unten, am Ende je ein Feld, das bei Übersteuerung zwei Sekunden rot bleibt.
- **Save, Save as, Export > Tracker project** fragen nach einer `.mt`-Datei. Aus `Song.mt` wird der Ordner `Song` mit `project.mt`, Patterns, Instrumenten und Samples, weil der Tracker sie so braucht. Fremde Projekte werden nicht überschrieben.
- **FILE > Import** ist ein Untermenü: Module, Pattern, Instrument, Sample, All files.

## Stand 0.24.1 (22.12.2026)

- **FILE:** Import steht jetzt unter dem Trennstrich, Export direkt darunter und ebenfalls als Untermenü: Project (MT), Samples (WAV), Stems (WAV).

## Stand 0.25.0 (22.12.2026)

- **Steps pro Pattern:** Das Feld "Length" in der Titelzeile ist einstellbar (EXE und VST): anklicken und tippen (1-128), mit gedrückter Maustaste hoch/runter ziehen (Umschalt = 8er-Schritte) oder Mausrad. Feste Werte unter TRACK > Steps per pattern. Gilt für alle 16 Spuren des Patterns. Beim Kürzen bleiben die Noten hinter dem Ende erhalten.
- **Neues Menü TRACK** mit **Song mixdown** (WAV, 44,1 kHz, 16 Bit, stereo): der ganze Song, wie PTVST ihn spielt, mit Mixer, Mute/Solo, Effekten, Tempowechseln und Ausklang. Ohne Song das gezeigte Pattern. Nicht enthalten: Effekte der Performance-Seite und MIDI-Spuren. Übersteuert der Song, sagt PTVST um wie viel dB.
- **FILE > Export > Instruments (PTI):** jedes Instrument als `.pti` in einem neuen Ordner "<Projekt> instruments".
- **EDIT > Preferences** öffnet ein Fenster mit den Seiten Display (Display zoom, Font size), Audio (nur EXE, bisher Menü AUDIO) und General (Tracker-Schalter, Log-Datei). Die Menüs PREFERENCES und AUDIO gibt es nicht mehr.
- **Display zoom** wie in BlissDaw: Automatic (Wert von Windows), 100, 125, 150, 175, 200 %. Er vergrößert alles, soweit die Titelzeile ins Fenster passt, und gilt für EXE und VST. PTVST.exe merkt sich jetzt auch die Schriftgröße.
- PTVST.exe ist bei Windows-Skalierung über 100 % jetzt scharf, vorher zog Windows das Bild groß.
- **Fehler behoben:** Stereo-Samples in `.pti` liegen beim Tracker als "erst alles links, dann alles rechts". PTVST las sie abwechselnd und spielte sie falsch.

## Stand 0.25.1 (23.12.2026)

- **MOD und IT leiser:** Samples aus Modulen kommen mit einem Drittel des Pegels herein. Die Mixer-Regler bleiben auf 80, die Pegelanzeige einer Spur geht damit bis höchstens 80 %, und vier Spuren zusammen übersteuern den Master nicht mehr. Schon gespeicherte Projekte ändern sich nicht; dafür das Modul neu importieren. XM liest PTVST weiterhin nicht.
- **Neues Projekt stoppt die Wiedergabe**, ebenso das Öffnen eines anderen Projekts oder Moduls. Der Cursor steht danach auf Step 1. "Reload project" spielt weiter. Läuft die DAW, bestimmt sie wie bisher.

## Stand 0.26.0 (23.12.2026)

- **Karte ohne VST-Mode:** HARDWARE > "Card as drive" geht jetzt auch allein. "VST mode" und "Card as drive" sind unabhängig: Wer den VST-Mode abwählt, behält das Laufwerk, und umgekehrt. Erst wenn beide aus sind, ist der Tracker wieder normal. Ist nur die Karte an, bewirken Tasten, Pads und Drehknopf in PTVST nichts. Es ist keine neue Firmware nötig; der Tracker zeigt dabei weiter "VST mode" auf seinem Display, und Power beendet beides.
- **Play am Tracker** startet und stoppt im VST-Mode die Wiedergabe, wie die Leertaste. Im Song-Fenster spielt Shift + Play nur das Pattern.
- **Schrittweite nach einer Note:** TRACK > Steps after a note (0 bis 16), auch mit Umschalt + Plus/Minus. Gilt für PC-Tastatur und MIDI-Noten bei gestoppter Wiedergabe. Die Statuszeile zeigt sie als "Add". Bleibt gespeichert (für alle Projekte). Am Ende des Patterns bleibt der Cursor stehen.

## Stand 0.26.1 (23.12.2026)

- **Tote Verbindung zum Tracker:** PTVST fragt den Tracker jetzt jede Sekunde nach seinem Zustand. Kommt keine Antwort, öffnet es den MIDI-Port neu (nach etwa 3 Sekunden). Ein Klick auf "VST mode" oder "Card as drive" geht dabei nicht verloren.
- **Power am Tracker bei offener Karte:** Aus dem VST-Mode heraus bleibt der Kartenmodus: Das Laufwerk verschwindet für einige Sekunden und kommt von selbst zurück. Noch einmal Power beendet auch die Karte. Nicht drücken, solange der PC auf die Karte schreibt.

## Stand 0.27.0 (23.12.2026)

- **Fenster mit den Tasten des Trackers umschalten (VST-Mode):** Song, Sample Playback, Sample Editor, Sample Recorder, Performance, Master (öffnet den Mixer) und Config. Params blättert durch Parameters, Effects und Envelopes.
- **Die acht Tasten unter dem Display:** Mixer: Mute, mit Shift Solo, gehalten + Drehknopf = Lautstärke. Performance: Spur an/aus, mit Shift Mute; nochmal Performance = Spuren 9-16. Recorder: 1 = Aufnahme/Stopp, 2 = Speichern; auch Rec startet und stoppt. Envelopes und Config: wählt die Spalte.
- **Pads in Performance:** wie am Tracker, Spalte = Effekt, Reihe = Wert (oberste Reihe = aus). Der Drehknopf ändert danach diesen Wert.
- **Frage beim Beenden (PTVST.exe):** Ist der Tracker noch im VST- oder Kartenmodus, fragt PTVST, ob er zurück in den normalen Modus soll. Ja gibt auch die Karte sauber frei. Ist darauf noch etwas offen, bleibt PTVST offen und sagt es. In der DAW kommt keine Frage.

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

## Stand 0.29.0 (23.12.2026)

- **Pads spielen Noten (VST-Mode):** in allen Fenstern außer Performance, mit dem gewählten Instrument. Unten links ist der tiefste Ton (C3), jede Reihe eine Oktave höher. Tonleiter, Grundton und Anordnung kommen aus dem Projekt, so wie sie am Tracker eingestellt sind. Bei Beat Slice spielt jedes Pad einen Slice.
- **Noten eingeben (REC, gestoppt):** Das Pad schreibt die Note, der Cursor geht um die Schrittweite weiter. Steht dort schon eine Note, bleibt ihr Instrument. In der Instrument-Spalte wählt das Pad das Instrument, in den Fx-Spalten den Wert.
- **Akkord eingeben:** mit Shift + rechts mehrere Spuren auf einem Step auswählen, dann mehrere Pads halten. Der Cursor geht weiter, wenn alle losgelassen sind.
- **Aufnehmen im Lauf (REC + Play, Notenspalte):** Die Note kommt auf den nächstgelegenen Step ab der gewählten Spur, beim Loslassen schreibt PTVST OFF. Mehrere Pads verteilen sich auf die nächsten Spuren. Belegte Steps bleiben stehen, dann nimmt PTVST die nächste freie Spur.
- **Fehler behoben:** Neue Projekte von PTVST hatten eine falsche Pad-Anordnung gespeichert, am Tracker lagen die Noten dadurch falsch auf den Pads. Einmal öffnen und speichern repariert es.

## Stand 0.30.0 (23.12.2026)

- **Tonleiter für die Pads einstellen:** VIEW > Project Config (F8), Gruppe Project: `Notes scale` (39 Tonleitern wie am Tracker), `Root note` (Grundton) und `Notes layout` (um wie viele Töne die nächste Pad-Reihe höher liegt, 12 = eine Oktave bei Chromatic). Gilt sofort und wird im Projekt gespeichert, der Tracker übernimmt es.
- **Stumme PTI-Instrumente behoben:** Bei vielen Beat-Slice-Dateien steht im Kopf eine etwas zu große Länge. PTVST lud dann das Instrument ohne Klang. Jetzt liest es solche Dateien wie der Tracker.
- **PC-Tastatur bei Beat Slice:** In Oktave 4 spielt die Taste Z (auf deutschen Tastaturen Y) den ersten Slice, die nächsten Tasten die folgenden. Vorher traf sie nur den letzten.
- Hat eine Datei keinen lesbaren Klang, meldet PTVST das beim Laden.

## Stand 0.31.0 (23.12.2026)

- **Sample Editor:** Pads und PC-Tastatur spielen den gewählten Bereich (Start bis End) in der Tonhöhe der Taste, egal welcher Play Mode eingestellt ist. Wie am Tracker ohne Filter, Hüllkurven und Effekte des Instruments.
- **Beat Slice von Hand gespielt:** Der Ton beginnt am Slice der Taste und läuft bis zum Ende des Samples weiter, solange du hältst. In Sample Playback wird der gespielte Slice zugleich ausgewählt.
- **Marker:** In Sample Editor und Sample Playback läuft eine Linie (seit 0.31.1 rot) an der Stelle mit, die gerade klingt (bei mehreren Tasten die zuletzt gedrückte, nicht bei Wavetable).
- Noten im Pattern und MIDI aus der DAW enden weiter am nächsten Slice, außer `Play Thru` ist an (Sample Playback, `More`).

## Stand 0.31.1 (23.12.2026)

- **MIDI-Keyboard im Sample Editor:** spielt jetzt wie Pads und PC-Tastatur ab `Start` bis zum Loslassen (höchstens bis `End`), die Taste bestimmt die Tonhöhe. Vorher kamen dort Slices, meist nur der letzte.
- Bei gestoppter Wiedergabe gilt ein MIDI-Keyboard auch sonst als von Hand gespielt: Beat Slices laufen weiter, solange die Taste gehalten wird. Slice 1 liegt auf MIDI-Note 36. Läuft die Wiedergabe, enden MIDI-Noten wie bisher am nächsten Slice.
- **Farben wie am Tracker:** Start, End und Loop-Punkte sind weiß, die Abspielposition ist rot. Slices bleiben gelb, der gewählte rot.

## Stand 0.31.2 (23.12.2026)

- **Fehler in `PTVST.exe` behoben:** Im Sample Editor spielte jede Taste den letzten Slice. Die Änderungen aus 0.31.0 und 0.31.1 (ab `Start` in der Tonhöhe der Taste, Beat Slice läuft beim Halten weiter) wirkten nur im Plugin, jetzt auch in der EXE.
- **Auch nur in der EXE:** Pads, die bei laufender Wiedergabe im Aufnahmemodus gespielt werden, werden jetzt ins Pattern geschrieben.

## Stand 0.32.0 (23.12.2026)

- **Samples spielen eine Oktave tiefer, wie am Tracker:** Ein Sample klingt bei C5 so, wie es aufgenommen ist (vorher bei C4). Gilt für alle Fenster, das Pattern, MIDI und den Export der Spuren als WAV. Notennamen und Projektdateien bleiben gleich.
- **Beat Slices** laufen in Originaltempo statt doppelt so schnell.
- **Wavetable** ist unverändert (A4 = 440 Hz, wie am Tracker).
- **`Preview` in Sample Playback** spielt das Sample wie aufgenommen, also gleich hoch wie bisher.
- **Songs, die in PTVST nach Gehör entstanden sind,** klingen hier jetzt eine Oktave tiefer. Am Tracker klingen sie wie bisher.
- **MOD- und IT-Import:** Neue Importe schreiben die Noten eine Oktave höher und klingen deshalb gleich hoch wie bisher. Vorher importierte Songs bitte neu importieren.

## Stand 0.33.0 (23.12.2026)

- **Alt halten = Instrumente, AltGr halten = Effekte:** wie die gehaltenen Tasten Instr und Fx1/Fx2 am Tracker. Eine Liste geht auf, Hoch/Runter geht einen Eintrag weiter, Links/Rechts zwölf. Beim Loslassen wird der Eintrag übernommen.
- **AltGr** (nur im Pattern) nimmt Fx 1, oder Fx 2, wenn der Cursor schon dort steht. Mit `1` und `2` wechselt die Liste die Spalte. `- - None` löscht den Effekt.
- **Alt** geht in allen Fenstern. Auf den Spuren ab 9 zeigt die Liste die 16 MIDI-Kanäle.
- Ins Pattern geschrieben wird nur mit REC, auch in alle markierten Steps. Ohne REC wird nur gewählt. Ein Instrument auf einem leeren Step setzt dort C5, wie am Tracker.
- Mausrad und Klick wählen auch. `Esc` bricht ab. Kurzes Antippen und Alt+Tab ändern nichts.

## Stand 0.33.1 (23.12.2026)

- Die Listen von Alt und AltGr zeigen unten keine Hinweistexte mehr.

## Stand 0.34.0 (23.12.2026)

- **Fill** wie am Tracker: im Pattern mit REC `Strg+F`, EDIT > Fill... oder am Tracker die vierte Taste unter dem Bildschirm. Füllt die Markierung, ohne Markierung die ganze Spur.
  - Where?: Note, No Note, Fx, No Fx, Random (Prozent), Each (jeder n-te Step), Euclidean (Anzahl gleichmäßig verteilt). Fill Type: Constant, From-To, Random. Bei Noten dazu die Tonleiter, bei Fx der Effekt.
  - Links/Rechts Spalte, Hoch/Runter Wert, `1`-`4` Noten/Instrumente/Fx 1/Fx 2, `Enter` füllt, `Esc` bricht ab. Maus und Mausrad gehen auch. Ein Fill ist ein Undo-Schritt.
- **Step** oben neben Length: so viele Schritte geht der Cursor nach einer Note weiter (0-16). Klicken und tippen, ziehen, Mausrad oder Umschalt und `+`/`-`.
- **Am Tracker** im Pattern: Taste 1, 2 oder 3 unter dem Bildschirm halten und drehen ändert Pattern, Length oder Step.
- Die Statusleiste zeigt nur noch den Zustand des Trackers und Meldungen. Oktave und Instrument stehen oben. Die Position heißt oben jetzt `Row`.

## Stand 0.35.0 (23.12.2026)

- **Fill auch für Micro-move und Volume:** Tasten `5` und `6` im Fill-Fenster oder die Reiter anklicken. Werte 0 bis 100. "Fx" und "No Fx" bei Where? heißt dort: Step hat schon einen Wert oder noch keinen.
- **Fill geht ohne REC**, `Strg+Z` auch.
- **Ansicht Micro-move und Volume:** `Strg+M`, VIEW > Micro-move and Volume, oder am Tracker `Note` noch einmal drücken, wenn der Cursor schon in der Notenspalte steht. Die beiden Fx-Spalten zeigen dann `m` und `V`. Mit REC ändern Rad, Pads und Delete am Tracker diese Werte.
- **Micro-move ist jetzt zu hören**, auch als Effekt `m`: die Note kommt später, bis fast einen ganzen Step. Gilt auch für MIDI, Song-Mixdown und Stems.
- **Volume pro Step wie am Tracker:** ersetzt die Lautstärke des Instruments und gilt bis zur nächsten Note, auch auf Steps ohne Note. Vorher wurde es dazugerechnet und galt nur einen Step.

## Stand 0.36.0 (23.12.2026)

- **Micro-move und Volume mit der PC-Tastatur:** Ansicht mit `Strg+M`, REC an, Cursor in die Spalte `m` oder `V`. Zahl tippen (0-100, auch Nummernblock), `Enter` geht weiter (um Step, mindestens einen). `+`/`-` ändert um 1. `Entf` löscht und geht weiter, die Rücktaste löscht nur. Alles gilt auch für eine Markierung.
- **Fill** steht jetzt ganz oben im Menü VIEW statt in EDIT und geht von jedem Fenster aus. `Strg+F` geht weiter im Pattern.
- Im Menü TRACK ist die Erklärung unten weg.

## Stand 0.37.0 (23.12.2026)

- **Werte der Effekte mit der PC-Tastatur:** mit REC in der Spalte Fx 1 oder Fx 2 tippen, was der Step zeigen soll, z. B. `120` bei Tempo oder `-20` bei Panning. `Enter`, `+`/`-`, `Entf` und Rücktaste wie bei Micro-move und Volume.
- Brüche ohne Strich: `13` ist 1/3. Hüllkurven (`w`, `y`) und MIDI Chord nehmen auch `A` bis `F`. Ein Roll behält beim Tippen seine Art. Sonderwerte ohne Zahl (z. B. Chance GL oder 1:2) gehen mit `+`/`-`.
- Ein Step ohne Effekt bekommt den zuletzt benutzten. In einer Markierung ändern sich nur Steps, die schon einen Effekt haben.
- `Entf` mit Markierung löscht in den Spalten Fx 1 und Fx 2 nur noch diese Spalte und braucht REC, wie am Tracker. In den Spalten Note und Instrument löscht es weiter ganze Steps.

## Stand 0.37.1 (24.12.2026)

- **VST: Pfeiltasten gehen direkt nach dem Einfügen**, auch wenn die DAW eigene Bedienelemente um PTVST legt (z. B. Studio One). PTVST holt sich den Tastaturfokus in der ersten Sekunde nach dem Öffnen und wenn die DAW ihn meldet, danach nicht mehr. Textfelder der DAW behalten ihre Tasten. Nach einem Klick außerhalb: einmal in PTVST klicken.
- Die Leertaste steuert dann ebenfalls PTVST, nicht die DAW.

## Stand 0.38.0 (25.12.2026)

- **VST: jede der 8 Sample-Spuren hat einen eigenen Stereo-Ausgang.** Neu ist der Ausgang für Track 1, bisher lag er immer auf Main. Reihenfolge der Busse: Main, Track 2 bis 8, Track 1. Track 1 steht hinten, damit das Routing in gespeicherten DAW-Projekten stimmt.
- Die Ausgänge schaltet man in der DAW ein. Nicht aktivierte Spuren, Delay, Reverb, Vorhören und live gespielte Noten liegen auf Main.
- Technik: `bus_track` in `plugin.cpp`, der Test in der Gruppe `audio` prüft jede Spur einzeln, alle zusammen und keine. In einer echten DAW noch nicht geprüft. BlissDaw aktiviert und spielt nur den ersten Ausgang (`vst3host.c`).

## Stand 0.38.1 (25.12.2026)

- **VST: Studio One bietet die Zusatzausgänge jetzt an.** Vom Nutzer in Studio One 6 bestätigt (25.12.2026, mit 0.39.1). Studio One nimmt keine Ausgänge vom Typ `kAux`, deshalb melden sich alle Busse als `kMain`. Ab Werk ist weiter nur Main aktiv.
- `install_windows.ps1` entfernt `PTVST_<version>.vst3` aus dem installierten Bundle. Im Bundle muss die Datei `PTVST.vst3` heißen.

## Stand 0.39.0 (25.12.2026)

- **MIDI-Dateien auf eine Spur ziehen** (`.mid`, `.midi`, `.smf`), auch über FILE > Import > All files (dann auf die Spur des Cursors). Die Spur unter der Maus bekommt einen gelben Rahmen.
- Die Spur wird ab Step 1 ersetzt, ein zu kurzes Pattern wird länger (bis 128 Steps). Leere Takte (4/4) am Anfang fallen weg. Rückgängig mit einem Schritt.
- Eine Spur spielt eine Note zugleich: bei Akkorden bleibt die höchste, bei zwei Noten in einem Step die erste. Verschiebungen im Step werden Micro-move, Lautstärken Volume. Was fehlt, steht in der Statuszeile.
- Mehrere Dateien, MIDI-Spuren oder Kanäle gehen auf die Spuren rechts daneben.
- Note-Off am Notenende. Auf Sample-Spuren nicht bei Noten bis zu einem Step, damit Drums ausklingen.
- Technik: `midi_import.*` (lesen, platzieren), `drop_target.*` (OLE, auch Dateien ohne Pfad). Das Log nennt unter `[drop] offered` die Formate, die die DAW anbietet. Ziehen direkt aus Studio One noch nicht geprüft. Test in der Gruppe `import`.

## Stand 0.39.1 (25.12.2026)

- **VST: F1 bis F9 wählen die Seiten von PTVST**, solange der Tastaturfokus im Editor ist, auch wenn die DAW sie sonst selbst nimmt (Studio One: F1 = Hilfe). Mit Strg, Umschalt oder Alt bleiben sie bei der DAW. Technik: Tastatur-Hooks des Fenster-Threads (`hook_keys` in `editor.cpp`), nicht in der EXE.
- Studio One gibt Clips aus dem Arrangement nicht an Plugin-Fenster weiter (kein `DragEnter`, obwohl das Fenster angemeldet ist). Umweg: Clip als `.mid` in einen Ordner ziehen, von dort aus dem Explorer nach PTVST.
- Das Log nennt unter `[bus]`, welche Ausgänge die DAW abfragt und einschaltet.
- Vom Nutzer in Studio One 6 bestätigt (25.12.2026): F1 und die einzelnen Ausgänge. Die Ausgänge klappen im Mischpult unter Instr. mit einem Klick auf den Namen des Instruments auf.
