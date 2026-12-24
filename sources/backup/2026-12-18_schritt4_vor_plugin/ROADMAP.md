# PTVST Roadmap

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

## Offen
- **Schritt 4:** Hardware: Panel-Modus der CE („_EP“, USB-MIDI 1209:0007) als Eingabe, Pad-Lichter zurück.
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
