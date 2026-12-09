#pragma once
#include "AppContext.h"
#include "Timeline.h"
#include "PianoRoll.h"
#include "Updater.h"
#include "ClaudeLink.h"
#include "MidiImport.h"

// ---------------------------------------------------------------------------
class PluginEditorWindow : public DocumentWindow
{
public:
    PluginEditorWindow (AudioPluginInstance& p, std::function<void (PluginEditorWindow*)> onClose)
        : DocumentWindow (p.getName(), ui::kPanel, DocumentWindow::closeButton),
          proc (&p), closeCb (std::move (onClose))
    {
        setUsingNativeTitleBar (true);
        if (auto* ed = p.createEditorIfNeeded())
        {
            setContentOwned (ed, true);
            setResizable (ed->isResizable(), false);
        }
        else
        {
            setContentOwned (new GenericAudioProcessorEditor (p), true);
        }
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }

    void closeButtonPressed() override { if (closeCb) closeCb (this); }

    AudioProcessor* proc;

private:
    std::function<void (PluginEditorWindow*)> closeCb;
};

// ---------------------------------------------------------------------------
class MainComponent : public Component,
                      public ui::Host,
                      public FileDragAndDropTarget,
                      private Timer,
                      private ChangeListener
{
public:
    static constexpr int kToolbarH = 52;
    static constexpr int kStatusH = 26;

    MainComponent (Engine& e, ApplicationProperties& p)
        : engine (e), props (p), arrangement (e, *this), roll (e, *this), resizeBar (*this)
    {
        setWantsKeyboardFocus (true);

        auto setupButton = [this] (TextButton& b, const String& text, const String& tip, std::function<void()> fn)
        {
            addAndMakeVisible (b);
            b.setButtonText (text);
            b.setTooltip (tip);
            b.setMouseClickGrabsKeyboardFocus (false);
            b.onClick = std::move (fn);
        };

        setupButton (fileBtn, "File", "New / Open / Save project", [this] { showFileMenu(); });
        setupButton (rewindBtn, "|<", "Back to the start (Home)", [this] { engine.setPosition (0.0); });
        setupButton (playBtn, "Play", "Play / pause (Space)", [this] { togglePlay(); });
        playBtn.setColour (TextButton::buttonOnColourId, Colour (0xff2f9e63));
        setupButton (stopBtn, "Stop", "Stop (Space)", [this] { stopTransport(); });
        setupButton (recBtn, "Record", "Record on the armed tracks (R)", [this] { toggleRecord(); });
        recBtn.setColour (TextButton::buttonOnColourId, ui::kRed);

        setupButton (metroBtn, "Click", "Metronome", [this] { engine.metronomeOn = metroBtn.getToggleState(); });
        metroBtn.setClickingTogglesState (true);
        metroBtn.setToggleState (engine.metronomeOn.load(), dontSendNotification);
        metroBtn.setColour (TextButton::buttonOnColourId, ui::kAccent);

        setupButton (countInBtn, "Count-in", "One bar of clicks before recording starts", [this] { engine.countInOn = countInBtn.getToggleState(); });
        countInBtn.setClickingTogglesState (true);
        countInBtn.setToggleState (engine.countInOn.load(), dontSendNotification);
        countInBtn.setColour (TextButton::buttonOnColourId, ui::kAccent);

        setupButton (loopBtn, "Loop", "Repeat the selected section (L). Select a section by dragging in the track area.",
                     [this] { engine.loopOn = loopBtn.getToggleState(); arrangement.repaintRange(); });
        loopBtn.setClickingTogglesState (true);
        loopBtn.setToggleState (engine.loopOn.load(), dontSendNotification);
        loopBtn.setColour (TextButton::buttonOnColourId, ui::kAccent);

        addAndMakeVisible (bpmCaption);
        bpmCaption.setText ("BPM", dontSendNotification);
        bpmCaption.setColour (Label::textColourId, ui::kDimText);
        bpmCaption.setJustificationType (Justification::centredRight);

        addAndMakeVisible (bpmLabel);
        bpmLabel.setEditable (false, true);
        bpmLabel.setText (String (engine.bpm.load(), 1), dontSendNotification);
        bpmLabel.setJustificationType (Justification::centred);
        bpmLabel.setColour (Label::backgroundColourId, Colours::black.withAlpha (0.35f));
        bpmLabel.setColour (Label::textColourId, ui::kText);
        bpmLabel.setTooltip ("Tempo (double-click to edit)");
        bpmLabel.onTextChange = [this] { applyBpm (bpmLabel.getText().getDoubleValue()); };

        addAndMakeVisible (tapBtn);
        tapBtn.setButtonText ("Tap");
        tapBtn.setTooltip ("Tap the tempo (T). Right-click to use a button on your MIDI keyboard for this.");
        tapBtn.onClick = [this] { registerTap (Time::getMillisecondCounterHiRes()); };
        tapBtn.onRightClick = [this] { showTapMenu(); };
        if (auto* us = props.getUserSettings())
        {
            engine.midiSniffer.tapKey = us->getIntValue ("tapKey", -1);
            followClock = us->getBoolValue ("followClock", false);
        }

        setupButton (sigBtn, signatureText(), "Time signature (beats per bar)", [this] { showSignatureMenu(); });

        addAndMakeVisible (midiLabel);
        midiLabel.setFont (Font (FontOptions (13.0f)));
        midiLabel.setColour (Label::textColourId, ui::kDimText);
        midiLabel.setMinimumHorizontalScale (1.0f);
        setupButton (panicBtn, "Stop all notes", "Silence every instrument right away (use if a note gets stuck)", [this] { engine.panic(); });
        refreshMidiInputsText();

        addAndMakeVisible (posLabel);
        posLabel.setFont (Font (FontOptions (15.0f, Font::bold)));
        posLabel.setColour (Label::textColourId, ui::kText);

        setupButton (addAudioBtn, "+ Audio Track", "Add a track that records from your sound card", [this] { engine.addTrack (Track::Type::Audio); markDirty(); });
        setupButton (addInstrBtn, "+ Instrument Track", "Add a track that plays a VST3 instrument from your MIDI keyboard", [this] { engine.addTrack (Track::Type::Instrument); markDirty(); });
        setupButton (settingsBtn, "Audio/MIDI Settings", "Choose your sound card and MIDI keyboard", [this] { showAudioSettings(); });
        setupButton (pluginsBtn, "Plug-ins", "Scan and manage VST3 plug-ins", [this] { showPluginManager(); });
        setupButton (exportBtn, "Export WAV", "Mix all tracks down to one WAV file", [this] { exportMixdown(); });

        addAndMakeVisible (masterSlider);
        masterSlider.setSliderStyle (Slider::LinearHorizontal);
        masterSlider.setTextBoxStyle (Slider::NoTextBox, true, 0, 0);
        masterSlider.setRange (0.0, 1.2, 0.001);
        masterSlider.setValue (engine.masterGain.load(), dontSendNotification);
        masterSlider.setDoubleClickReturnValue (true, 0.9);
        masterSlider.setTooltip ("Master volume");
        masterSlider.onValueChange = [this] { engine.masterGain = (float) masterSlider.getValue(); markDirty(); };

        addAndMakeVisible (arrangement);
        addChildComponent (resizeBar);
        addChildComponent (roll);

        engine.onPluginWillBeDestroyed = [this] (AudioProcessor* proc)
        {
            for (int i = editors.size(); --i >= 0;)
                if (editors[i]->proc == proc) editors.remove (i);
        };

        engine.addChangeListener (this);
        engine.deviceManager.addChangeListener (this);
        engine.knownPlugins.addChangeListener (this);

        arrangement.rebuild();
        startTimerHz (30);

        MessageManager::callAsync ([safe = SafePointer<MainComponent> (this)]
        {
            if (safe == nullptr) return;
            safe->grabKeyboardFocus();
            if (safe->engine.knownPlugins.getNumTypes() == 0) safe->scanForPlugins();
            if (safe != nullptr) safe->reportPreviousUpdate();
            if (safe != nullptr) safe->checkForUpdates (false);
        });
    }

    ~MainComponent() override
    {
        stopTimer();
        engine.onPluginWillBeDestroyed = nullptr;
        engine.removeChangeListener (this);
        engine.deviceManager.removeChangeListener (this);
        engine.knownPlugins.removeChangeListener (this);
        editors.clear();
    }

    std::function<void (const String&)> onTitleChanged;

    // ---- ui::Host -----------------------------------------------------------
    void markDirty() override { dirty = true; updateTitle(); }

    void contentChanged() override
    {
        arrangement.updateSizes();
        if (rollVisible) roll.refresh();
    }

    void pickPlugin (int trackId, bool instrument) override
    {
        std::vector<PluginDescription> list;
        for (auto& d : engine.knownPlugins.getTypes())
            if (d.isInstrument == instrument) list.push_back (d);
        std::sort (list.begin(), list.end(), [] (const PluginDescription& a, const PluginDescription& b)
                   { return a.name.compareIgnoreCase (b.name) < 0; });

        PopupMenu menu;
        if (list.empty())
        {
            menu.addItem (-1, String ("(no ") + (instrument ? "instrument" : "effect") + " plug-ins found yet)", false);
        }
        else if (list.size() <= 18)
        {
            for (size_t i = 0; i < list.size(); ++i) menu.addItem ((int) i + 1, list[i].name);
        }
        else
        {
            std::map<String, PopupMenu> byMaker;
            for (size_t i = 0; i < list.size(); ++i)
            {
                auto maker = list[i].manufacturerName.isEmpty() ? String ("Other") : list[i].manufacturerName;
                byMaker[maker].addItem ((int) i + 1, list[i].name);
            }
            for (auto& kv : byMaker) menu.addSubMenu (kv.first, kv.second);
        }
        menu.addSeparator();
        menu.addItem (100000, "Scan for plug-ins...");

        menu.showMenuAsync (PopupMenu::Options(), [this, safe = SafePointer<MainComponent> (this), list, trackId, instrument] (int r)
        {
            if (safe == nullptr || r <= 0) return;
            if (r == 100000) { scanForPlugins(); return; }
            if ((size_t) r > list.size()) return;
            const auto desc = list[(size_t) r - 1];
            engine.loadPluginAsync (desc, [safe, trackId, instrument, desc] (std::unique_ptr<AudioPluginInstance> inst, const String& err)
            {
                if (safe == nullptr) return;
                if (inst == nullptr)
                {
                    AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Plug-in",
                                                      "Could not load \"" + desc.name + "\".\n" + err);
                    return;
                }
                if (instrument) safe->engine.setInstrument (trackId, std::move (inst), desc);
                else            safe->engine.addEffect (trackId, std::move (inst), desc);
                safe->markDirty();
            });
        });
    }

    void openPluginEditor (AudioPluginInstance& p) override
    {
        for (auto* w : editors)
            if (w->proc == &p) { w->toFront (true); return; }
        editors.add (new PluginEditorWindow (p, [safe = SafePointer<MainComponent> (this)] (PluginEditorWindow* w)
        {
            MessageManager::callAsync ([safe, w]
            {
                if (safe != nullptr)
                    for (int i = safe->editors.size(); --i >= 0;)
                        if (safe->editors[i] == w) safe->editors.remove (i);
            });
        }));
    }

    void selectClip (const ui::Selection& s) override
    {
        selection = s;
        if (s.valid() && s.isMidi)
        {
            roll.setClip (s.trackId, s.clipId);
            showRoll (true);
        }
        arrangement.repaintLanes();
    }

    ui::Selection getSelection() const override { return selection; }
    void closePianoRoll() override { showRoll (false); }

    // ---- transport ------------------------------------------------------------
    String signatureText() const { return String (engine.sigNum.load()) + "/" + String (engine.sigDen.load()); }

    void showSignatureMenu()
    {
        struct Sig { int num, den; };
        static const Sig common[] = { { 2, 4 }, { 3, 4 }, { 4, 4 }, { 5, 4 }, { 6, 4 }, { 7, 4 },
                                      { 3, 8 }, { 6, 8 }, { 7, 8 }, { 9, 8 }, { 12, 8 }, { 2, 2 }, { 3, 2 } };
        PopupMenu m;
        int id = 1;
        for (auto& s : common)
            m.addItem (id++, String (s.num) + "/" + String (s.den), true,
                       s.num == engine.sigNum.load() && s.den == engine.sigDen.load());
        m.addSeparator();
        m.addItem (1000, "Custom...");
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (&sigBtn),
                         [this, safe = SafePointer<MainComponent> (this)] (int r)
        {
            if (safe == nullptr || r <= 0) return;
            if (r == 1000) { askCustomSignature(); return; }
            if (r <= (int) (sizeof (common) / sizeof (common[0])))
                setSignature (common[r - 1].num, common[r - 1].den);
        });
    }

    void askCustomSignature()
    {
        auto* w = new AlertWindow ("Time signature", "Beats per bar (1-32) and note value (2, 4, 8 or 16):", MessageBoxIconType::NoIcon);
        w->addTextEditor ("num", String (engine.sigNum.load()), "Beats per bar");
        w->addTextEditor ("den", String (engine.sigDen.load()), "Note value");
        w->addButton ("OK", 1, KeyPress (KeyPress::returnKey));
        w->addButton ("Cancel", 0, KeyPress (KeyPress::escapeKey));
        w->enterModalState (true, ModalCallbackFunction::create ([this, safe = SafePointer<MainComponent> (this), w] (int result)
        {
            if (safe != nullptr && result == 1)
                setSignature (w->getTextEditorContents ("num").getIntValue(), w->getTextEditorContents ("den").getIntValue());
        }), true);
    }

    void setSignature (int num, int den)
    {
        if (den != 2 && den != 4 && den != 8 && den != 16) { den = 4; }
        num = jlimit (1, 32, num);
        engine.sigNum = num;
        engine.sigDen = den;
        sigBtn.setButtonText (signatureText());
        markDirty();
        contentChanged();
        arrangement.repaintAll();
    }

    void togglePlay()
    {
        if (engine.playing.load()) stopTransport();
        else engine.play();
    }

    void stopTransport()
    {
        const bool wasRecording = engine.recording.load();
        engine.stop();
        if (wasRecording) markDirty();
        arrangement.updatePlayhead();
    }

    void toggleRecord()
    {
        if (engine.recording.load()) { stopTransport(); return; }
        if (engine.playing.load()) engine.stop();
        String err;
        if (! engine.startRecording (err))
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "Cannot record yet", err);
    }

    bool keyPressed (const KeyPress& k) override
    {
        const auto ctrl = ModifierKeys::ctrlModifier;
        if (k == KeyPress::spaceKey) { togglePlay(); return true; }
        if (k == KeyPress::escapeKey)
        {
            if (engine.midiSniffer.learning.load()) { engine.midiSniffer.learning = false; return true; }
            stopTransport();
            return true;
        }
        if (k == KeyPress ('t')) { registerTap (Time::getMillisecondCounterHiRes()); return true; }
        if (k == KeyPress::homeKey) { engine.setPosition (0.0); return true; }
        if (k == KeyPress ('r')) { toggleRecord(); return true; }
        if (k == KeyPress ('l'))
        {
            engine.loopOn = ! engine.loopOn.load();
            loopBtn.setToggleState (engine.loopOn.load(), dontSendNotification);
            arrangement.repaintRange();
            return true;
        }
        if (k == KeyPress ('s', ctrl, 0)) { saveProject(); return true; }
        if (k == KeyPress ('o', ctrl, 0)) { openProject(); return true; }
        if (k == KeyPress ('n', ctrl, 0)) { newProject(); return true; }
        if (k == KeyPress ('e', ctrl, 0)) { exportMixdown(); return true; }
        return false;
    }

    // ---- project files -----------------------------------------------------------
    void showFileMenu()
    {
        PopupMenu m;
        m.addItem (1, "New project");
        m.addItem (2, "Open project...");
        m.addItem (3, "Save project");
        m.addItem (4, "Save project as...");
        m.addSeparator();
        m.addItem (10, "Import audio file...");
        m.addItem (11, "Import MIDI file(s)...");
        m.addSeparator();
        m.addItem (6, "Copy project for Claude");
        m.addItem (7, "Copy selected section for Claude", engine.hasLoopRange());
        m.addItem (8, "Apply changes from Claude (clipboard)...");
        m.addItem (9, "Undo Claude's changes", claudeUndo.valid);
        m.addSeparator();
        m.addItem (5, "Check for updates...");
        m.showMenuAsync (PopupMenu::Options().withTargetComponent (&fileBtn), [this, safe = SafePointer<MainComponent> (this)] (int r)
        {
            if (safe == nullptr) return;
            if (r == 10) { importAudio(); return; }
            if (r == 11) { importMidi(); return; }
            if (r == 6 || r == 7) { copyForClaude (r == 7); return; }
            if (r == 8) { applyFromClaude(); return; }
            if (r == 9) { undoClaude(); return; }
            if (r == 1) newProject();
            else if (r == 2) openProject();
            else if (r == 3) saveProject();
            else if (r == 4) saveProjectAs();
            else if (r == 5) checkForUpdates (true);
        });
    }

    // ---- importing audio files ---------------------------------------------------------
    static bool isAudioFile (const File& f)
    {
        return f.hasFileExtension ("wav;aif;aiff;flac;mp3;ogg;wma");
    }

    static bool isMidiFile (const File& f)
    {
        return f.hasFileExtension ("mid;midi");
    }

    bool isInterestedInFileDrag (const StringArray& files) override
    {
        for (auto& f : files) if (isAudioFile (File (f)) || isMidiFile (File (f))) return true;
        return false;
    }

    void filesDropped (const StringArray& files, int, int) override
    {
        Array<File> midi;
        for (auto& f : files)
            if (isMidiFile (File (f))) midi.add (File (f));
        if (! midi.isEmpty()) { importMidiFiles (midi); return; }

        for (auto& f : files)
            if (isAudioFile (File (f))) { importAudioFile (File (f)); return; }
    }

    // ---- importing MIDI files ----------------------------------------------------------
    void importMidi()
    {
        if (! importDir.isDirectory()) importDir = File::getSpecialLocation (File::userMusicDirectory);
        chooser = std::make_unique<FileChooser> ("Import MIDI file(s)", importDir, "*.mid;*.midi");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles
                                  | FileBrowserComponent::canSelectMultipleItems,
                              [this, safe = SafePointer<MainComponent> (this)] (const FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto results = fc.getResults();
            if (results.isEmpty()) return;
            importDir = results.getReference (0).getParentDirectory();
            importMidiFiles (results);
        });
    }

    // Each file becomes one MIDI clip, placed at the start of the bar the playhead is in. One file goes on the
    // selected instrument track (or the first one). Several files go on consecutive instrument tracks, so that
    // the parts of a kit play together; new instrument tracks are added when there are not enough.
    void importMidiFiles (Array<File> files)
    {
        constexpr int maxFilesAtOnce = 16;
        String problems;
        if (files.size() > maxFilesAtOnce)
        {
            problems += "Only the first " + String (maxFilesAtOnce) + " of " + String (files.size()) + " files were imported.\n";
            files.removeRange (maxFilesAtOnce, files.size() - maxFilesAtOnce);
        }

        std::vector<Track*> instruments;
        for (auto& t : engine.tracks) if (t->type == Track::Type::Instrument) instruments.push_back (t.get());

        size_t next = 0;
        for (size_t i = 0; i < instruments.size(); ++i)
            if (instruments[i]->id == selection.trackId) { next = i; break; }

        const double bar = engine.beatsPerBar();
        const double startBeat = std::floor (jmax (0.0, engine.positionBeats.load()) / bar + 1.0e-9) * bar;

        ui::Selection last;
        int imported = 0;
        for (auto& f : files)
        {
            midiimport::Parsed p;
            String err;
            if (! midiimport::parse (f, p, err))
            {
                problems += f.getFileName() + ": " + err + "\n";
                continue;
            }

            Track* target = next < instruments.size() ? instruments[next] : nullptr;
            if (target == nullptr)
            {
                target = engine.addTrack (Track::Type::Instrument);
                instruments.push_back (target);
            }
            ++next;

            MidiClip c;
            c.id = engine.nextId();
            auto stem = f.getFileNameWithoutExtension();
            if (stem.length() > 24 && stem.containsChar ('_')) stem = stem.fromLastOccurrenceOf ("_", false, false);
            c.name = stem;
            c.startBeat = startBeat;
            for (auto& pn : p.notes)
            {
                Note n;
                n.id = engine.nextId();
                n.pitch = pn.pitch;
                n.start = pn.start;
                n.length = pn.length;
                n.velocity = pn.velocity;
                c.notes.push_back (n);
            }
            c.lengthBeats = jmax (bar, std::ceil (p.endBeat / bar - 1.0e-9) * bar);

            last.trackId = target->id;
            last.clipId = c.id;
            last.isMidi = true;
            {
                const ScopedLock sl (engine.lock);
                target->midiClips.push_back (std::move (c));
            }
            ++imported;
        }

        if (imported > 0)
        {
            if (imported == 1) selectClip (last);
            markDirty();
            contentChanged();
            arrangement.repaintLanes();
        }
        if (problems.isNotEmpty())
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Import MIDI", problems.trimEnd());
    }

    void importAudio()
    {
        if (! importDir.isDirectory()) importDir = File::getSpecialLocation (File::userMusicDirectory);
        chooser = std::make_unique<FileChooser> ("Import audio file", importDir, "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg;*.wma");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                              [this, safe = SafePointer<MainComponent> (this)] (const FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (f.existsAsFile())
            {
                importDir = f.getParentDirectory();
                importAudioFile (f);
            }
        });
    }

    // Puts the file on the selected audio track (or the first one) at the playhead.
    void importAudioFile (const File& f)
    {
        AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> reader (fm.createReaderFor (f));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Import audio",
                                              "Could not read this file as audio:\n" + f.getFullPathName());
            return;
        }
        if (reader->lengthInSamples > (int64) (reader->sampleRate * 60.0 * 30.0))
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Import audio", "This file is longer than 30 minutes.");
            return;
        }

        Track* target = engine.findTrack (selection.trackId);
        if (target == nullptr || target->type != Track::Type::Audio)
        {
            target = nullptr;
            for (auto& t : engine.tracks) if (t->type == Track::Type::Audio) { target = t.get(); break; }
        }
        if (target == nullptr)
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Import audio",
                                              "There is no audio track yet. Add an audio track first, then import the file.");
            return;
        }

        const int len = (int) reader->lengthInSamples;
        AudioClip c;
        c.id = engine.nextId();
        c.name = f.getFileNameWithoutExtension();
        c.startBeat = jmax (0.0, engine.positionBeats.load());
        c.sampleRate = reader->sampleRate;
        c.data = std::make_shared<AudioBuffer<float>> (jmin (2, (int) reader->numChannels), len);
        reader->read (c.data.get(), 0, len, 0, true, true);
        c.offsetSamples = 0;
        c.lengthSamples = len;
        c.buildPeaks();

        ui::Selection s;
        s.trackId = target->id;
        s.clipId = c.id;
        s.isMidi = false;
        {
            const ScopedLock sl (engine.lock);
            target->audioClips.push_back (std::move (c));
        }
        selectClip (s);
        markDirty();
        contentChanged();
        arrangement.repaintLanes();
    }

    // ---- talking to Claude (copy / paste, no network) ------------------------------
    void copyForClaude (bool sectionOnly)
    {
        SystemClipboard::copyTextToClipboard (claudelink::exportProject (engine, sectionOnly));
        AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "Copied for Claude",
            "A description of the project was copied.\n\nPaste it into your chat with Claude (Ctrl+V) and say what you want changed. "
            "When Claude answers with a block of edits, copy that block and choose File > Apply changes from Claude.");
    }

    void applyFromClaude()
    {
        Array<var> ops;
        StringArray lines;
        String error;
        if (! claudelink::prepare (engine, SystemClipboard::getTextFromClipboard(), ops, lines, error))
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Changes from Claude", error);
            return;
        }
        String list;
        for (int i = 0; i < jmin (14, lines.size()); ++i) list += "- " + lines[i] + "\n";
        if (lines.size() > 14) list += "... and " + String (lines.size() - 14) + " more\n";

        SafePointer<MainComponent> safe (this);
        AlertWindow::showAsync (MessageBoxOptions().withIconType (MessageBoxIconType::QuestionIcon)
                                    .withTitle ("Apply changes from Claude?")
                                    .withMessage (String (ops.size()) + " change(s):\n\n" + list
                                                  + "\nYou can undo them with File > Undo Claude's changes.")
                                    .withButton ("Apply").withButton ("Cancel"),
                                [safe, ops] (int r)
        {
            if (safe == nullptr || r != 1) return;      // first button = 1, Cancel = 0
            MessageManager::callAsync ([safe, ops] { if (safe != nullptr) safe->doApplyFromClaude (ops); });
        });
    }

    void doApplyFromClaude (const Array<var>& ops)
    {
        stopTransport();
        selection = {};
        showRoll (false);
        claudeUndo = claudelink::takeSnapshot (engine);
        const auto res = claudelink::apply (engine, ops);
        syncAfterClaude();

        String msg = String (res.applied) + " change(s) applied.";
        if (res.problems.size() > 0)
            msg += "\n\nNot applied:\n- " + res.problems.joinIntoString ("\n- ");
        AlertWindow::showMessageBoxAsync (res.problems.size() > 0 ? MessageBoxIconType::WarningIcon : MessageBoxIconType::InfoIcon,
                                          "Changes from Claude", msg);
    }

    void undoClaude()
    {
        if (! claudeUndo.valid) return;
        stopTransport();
        selection = {};
        showRoll (false);
        claudelink::restoreSnapshot (engine, claudeUndo);
        claudeUndo = {};
        syncAfterClaude();
    }

    void syncAfterClaude()
    {
        bpmLabel.setText (String (engine.bpm.load(), 1), dontSendNotification);
        sigBtn.setButtonText (signatureText());
        markDirty();
        contentChanged();
        engine.sendChangeMessage();
        arrangement.repaintLanes();
        repaint();
    }

    void newProject()
    {
        confirmDiscard ([this]
        {
            stopTransport();
            selection = {};
            showRoll (false);
            engine.clearProject();
            engine.bpm = 120.0;
            engine.sigNum = 4;
            engine.sigDen = 4;
            sigBtn.setButtonText (signatureText());
            engine.masterGain = 0.9f;
            bpmLabel.setText ("120.0", dontSendNotification);
            masterSlider.setValue (0.9, dontSendNotification);
            engine.setPosition (0.0);
            projectFile = File();
            dirty = false;
            updateTitle();
            engine.sendChangeMessage();
        });
    }

    void openProject()
    {
        SafePointer<MainComponent> safe (this);
        confirmDiscard ([this, safe]
        {
            if (safe == nullptr) return;
            chooser = std::make_unique<FileChooser> ("Open project", projectFile.getParentDirectory(), "*.sdaw");
            chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                                  [this, safe] (const FileChooser& fc)
            {
                if (safe == nullptr) return;
                auto f = fc.getResult();
                if (f.existsAsFile()) loadFile (f);
            });
        });
    }

    void loadFile (const File& f)
    {
        stopTransport();
        selection = {};
        showRoll (false);
        String warnings;
        if (! engine.loadProject (f, warnings))
        {
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Open project", warnings);
            return;
        }
        projectFile = f;
        dirty = false;
        bpmLabel.setText (String (engine.bpm.load(), 1), dontSendNotification);
        sigBtn.setButtonText (signatureText());
        masterSlider.setValue (engine.masterGain.load(), dontSendNotification);
        updateTitle();
        if (warnings.isNotEmpty())
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Some things could not be loaded", warnings);
    }

    void saveProject (std::function<void (bool)> done = {})
    {
        if (projectFile == File()) saveProjectAs (std::move (done));
        else doSave (projectFile, std::move (done));
    }

    void saveProjectAs (std::function<void (bool)> done = {})
    {
        auto startDir = projectFile != File() ? projectFile
                                              : File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("My song.sdaw");
        chooser = std::make_unique<FileChooser> ("Save project", startDir, "*.sdaw");
        chooser->launchAsync (FileBrowserComponent::saveMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::warnAboutOverwriting,
                              [this, safe = SafePointer<MainComponent> (this), done] (const FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (f == File()) { if (done) done (false); return; }
            doSave (f.withFileExtension ("sdaw"), done);
        });
    }

    void doSave (const File& f, std::function<void (bool)> done)
    {
        String err;
        const bool ok = engine.saveProject (f, err);
        if (ok) { projectFile = f; dirty = false; updateTitle(); }
        else AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Save project", err);
        if (done) done (ok);
    }

    void confirmDiscard (std::function<void()> proceed)
    {
        if (! dirty) { proceed(); return; }
        AlertWindow::showAsync (MessageBoxOptions().withIconType (MessageBoxIconType::QuestionIcon)
                                    .withTitle ("Unsaved changes")
                                    .withMessage ("Do you want to save your project first?")
                                    .withButton ("Save").withButton ("Don't save").withButton ("Cancel"),
                                [this, safe = SafePointer<MainComponent> (this), proceed] (int r)
        {
            if (safe == nullptr) return;
            // JUCE reports the first button as 1, the second as 2 and the last (Cancel) as 0.
            if (r == 1) saveProject ([proceed] (bool ok) { if (ok) proceed(); });
            else if (r == 2) proceed();
        });
    }

    // ---- updates --------------------------------------------------------------------
    void checkForUpdates (bool manual)
    {
        if (updateCheckRunning) return;
        if (updater::isDevBuild())
        {
            if (manual)
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "Updates",
                                                  "This is a development build, so it cannot update itself.");
            return;
        }
        updateCheckRunning = true;
        SafePointer<MainComponent> safe (this);
        Thread::launch ([safe, manual]
        {
            const auto info = updater::fetchLatest();
            MessageManager::callAsync ([safe, manual, info]
            {
                if (safe == nullptr) return;
                safe->updateCheckRunning = false;
                safe->handleUpdateInfo (info, manual);
            });
        });
    }

    // If the last start was an update attempt, tell the person whether it actually worked.
    void reportPreviousUpdate()
    {
        const auto expected = updater::takePending();
        if (expected.isEmpty()) return;
        if (expected.equalsIgnoreCase (updater::currentId()))
        {
            updater::log ("startup: update to " + expected + " succeeded");
            return;
        }
        updater::log ("startup: expected " + expected + " but running " + updater::currentId());
        AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Update did not install",
            "The installer was started, but this is still the old version.\n\nRunning:  " + updater::shortId (updater::currentId())
            + "\nExpected: " + updater::shortId (expected)
            + "\n\nProgram location:\n" + File::getSpecialLocation (File::currentExecutableFile).getFullPathName()
            + "\n\nPlease send the files SimpleDAW-update.log and SimpleDAW-setup.log from the folder:\n"
            + updater::logFile().getParentDirectory().getFullPathName());
    }

    void handleUpdateInfo (const updater::Info& info, bool manual)
    {
        if (! info.ok)
        {
            if (manual)
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Updates", info.error);
            return;
        }
        if (! updater::isNewer (info))
        {
            if (manual)
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::InfoIcon, "Updates", "You already have the latest version.");
            return;
        }
        SafePointer<MainComponent> safe (this);
        AlertWindow::showAsync (MessageBoxOptions().withIconType (MessageBoxIconType::QuestionIcon)
                                    .withTitle ("Update available")
                                    .withMessage ("A new version of Simple DAW is available.\n\nInstalled: " + updater::shortId (updater::currentId())
                                                  + "\nAvailable: " + updater::shortId (info.latestId)
                                                  + "\n\nUpdate now? The program will close and reopen by itself.")
                                    .withButton ("Update now").withButton ("Later"),
                                [safe, info] (int r)
        {
            if (safe == nullptr || r != 1) return;      // first button = 1, "Later" = 0
            safe->confirmDiscard ([safe, info]
            {
                // Run after the dialog has fully closed, not from inside its callback.
                MessageManager::callAsync ([safe, info] { if (safe != nullptr) safe->runUpdate (info); });
            });
        });
    }

    void runUpdate (const updater::Info& info)
    {
        struct Job : ThreadWithProgressWindow
        {
            Job (String u, File d) : ThreadWithProgressWindow ("Downloading update...", true, true), url (std::move (u)), dest (std::move (d)) {}
            void run() override
            {
                ok = updater::download (url, dest, [this] (double p) { setProgress (p); return ! threadShouldExit(); }, error);
            }
            String url;
            File dest;
            bool ok = false;
            String error;
        };

        const auto installer = File::getSpecialLocation (File::tempDirectory).getChildFile ("SimpleDAW-Setup.exe");
        updater::log ("runUpdate: downloading " + info.downloadUrl);
        Job job (info.downloadUrl, installer);
        job.runThread();
        if (! job.ok)
        {
            updater::log ("runUpdate: download failed: " + job.error);
            if (job.error != "Cancelled.")
                AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Update", job.error);
            return;
        }

        stopTransport();
        dirty = false;     // the person already decided about unsaved changes; the installer must be able to close us
        updater::log ("runUpdate: starting " + installer.getFullPathName());
        updater::writePending (info.latestId);
        const String args = "/SILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS /RELAUNCH=1 /LOG=\""
                            + updater::installerLogFile().getFullPathName() + "\"";
        if (! installer.startAsProcess (args))
        {
            updater::log ("runUpdate: startAsProcess failed");
            updater::pendingFile().deleteFile();
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Update",
                                              "Could not start the installer (it may have been blocked by antivirus or Windows):\n"
                                              + installer.getFullPathName());
            return;
        }
        updater::log ("runUpdate: installer started, quitting");
        // Give Windows a moment to really start the installer before this program exits.
        Timer::callAfterDelay (800, [] { JUCEApplication::getInstance()->quit(); });
    }

    void requestQuit()
    {
        confirmDiscard ([] { JUCEApplication::getInstance()->quit(); });
    }

    // ---- tempo from taps / keyboard ---------------------------------------------------
    void applyBpm (double v)
    {
        v = jlimit (30.0, 300.0, v);
        engine.bpm = v;
        bpmLabel.setText (String (v, 1), dontSendNotification);
        markDirty();
        contentChanged();
        arrangement.repaintLanes();
    }

    void registerTap (double nowMs)
    {
        if (! tapTimes.empty() && nowMs - tapTimes.back() > 2500.0) tapTimes.clear();
        tapTimes.push_back (nowMs);
        if (tapTimes.size() > 6) tapTimes.erase (tapTimes.begin());
        if (tapTimes.size() < 2) return;
        const double avg = (tapTimes.back() - tapTimes.front()) / (double) (tapTimes.size() - 1);
        if (avg > 0.0) applyBpm (std::round (60000.0 / avg * 10.0) / 10.0);
    }

    void showTapMenu()
    {
        PopupMenu m;
        m.addItem (1, "Use a button on my MIDI keyboard as TAP TEMPO...  (then press it)");
        m.addItem (2, "Forget the keyboard button  (now: " + Engine::MidiSniffer::describeKey (engine.midiSniffer.tapKey.load()) + ")",
                   engine.midiSniffer.tapKey.load() >= 0);
        m.addSeparator();
        m.addItem (3, "Follow the tempo (MIDI clock) sent by the keyboard", true, followClock);
        SafePointer<MainComponent> safe (this);
        m.showMenuAsync ({}, [safe] (int r)
        {
            if (safe == nullptr) return;
            auto& sn = safe->engine.midiSniffer;
            if (r == 1) { sn.learnedStamp = 0; sn.learning = true; }
            else if (r == 2) { sn.tapKey = -1; safe->saveSettings(); }
            else if (r == 3) { safe->followClock = ! safe->followClock; safe->saveSettings(); }
        });
    }

    void pollTempoInput()
    {
        auto& sn = engine.midiSniffer;
        for (const double t : sn.takeTaps()) registerTap (t);

        if (sn.learnedStamp.load() != 0 && ! sn.learning.load() && sn.learnedStamp.load() != lastLearnedStamp)
        {
            lastLearnedStamp = sn.learnedStamp.load();
            saveSettings();
        }

        if (followClock && ! engine.recording.load())
        {
            const double kb = sn.getClockBpm (1000);
            if (kb >= 30.0 && kb <= 300.0)
            {
                const double rounded = std::round (kb * 2.0) / 2.0;       // steady, half-BPM steps
                if (std::abs (rounded - engine.bpm.load()) >= 0.5) applyBpm (rounded);
            }
        }
    }

    void saveSettings()
    {
        auto* us = props.getUserSettings();
        if (us == nullptr) return;
        us->setValue ("tapKey", engine.midiSniffer.tapKey.load());
        us->setValue ("followClock", followClock);
        if (auto xml = engine.deviceManager.createStateXml()) us->setValue ("audioDeviceState", xml.get());
        if (auto xml = engine.knownPlugins.createXml()) us->setValue ("knownPlugins", xml.get());
        us->saveIfNeeded();
    }

    // ---- dialogs ----------------------------------------------------------------------
    void showAudioSettings()
    {
        auto* c = new AudioDeviceSelectorComponent (engine.deviceManager, 0, 16, 0, 2, true, false, true, false);
        c->setSize (540, 500);
        DialogWindow::LaunchOptions o;
        o.content.setOwned (c);
        o.dialogTitle = "Audio / MIDI Settings";
        o.componentToCentreAround = this;
        o.dialogBackgroundColour = ui::kPanel;
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.launchAsync();
    }

    void showPluginManager()
    {
        auto pedal = props.getUserSettings()->getFile().getSiblingFile ("RecentlyCrashedPluginsList");
        auto* c = new PluginListComponent (engine.formatManager, engine.knownPlugins, pedal, props.getUserSettings(), true);
        c->setSize (720, 500);
        DialogWindow::LaunchOptions o;
        o.content.setOwned (c);
        o.dialogTitle = "VST3 Plug-ins  (Options > Scan for new or updated VST3 plug-ins)";
        o.componentToCentreAround = this;
        o.dialogBackgroundColour = ui::kPanel;
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = true;
        o.launchAsync();
    }

    void scanForPlugins()
    {
        struct ScanJob : ThreadWithProgressWindow
        {
            ScanJob (Engine& e, File p) : ThreadWithProgressWindow ("Looking for VST3 plug-ins...", true, true), engine (e), pedal (std::move (p)) {}
            void run() override
            {
                for (int i = 0; i < engine.formatManager.getNumFormats(); ++i)
                {
                    auto* fmt = engine.formatManager.getFormat (i);
                    PluginDirectoryScanner scanner (engine.knownPlugins, *fmt, fmt->getDefaultLocationsToSearch(), true, pedal);
                    String name;
                    for (;;)
                    {
                        if (threadShouldExit()) return;
                        setStatusMessage ("Checking: " + name);
                        setProgress (scanner.getProgress());
                        if (! scanner.scanNextFile (true, name)) break;
                    }
                }
            }
            Engine& engine;
            File pedal;
        };

        ScanJob job (engine, props.getUserSettings()->getFile().getSiblingFile ("RecentlyCrashedPluginsList"));
        job.runThread();
        saveSettings();
    }

    void exportMixdown()
    {
        if (engine.recording.load()) return;
        stopTransport();
        auto start = projectFile != File() ? projectFile.withFileExtension ("wav")
                                           : File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("Mixdown.wav");
        chooser = std::make_unique<FileChooser> ("Export mixdown", start, "*.wav");
        chooser->launchAsync (FileBrowserComponent::saveMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::warnAboutOverwriting,
                              [this, safe = SafePointer<MainComponent> (this)] (const FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (f == File()) return;
            runExport (f.withFileExtension ("wav"));
        });
    }

    void runExport (const File& f)
    {
        struct Job : ThreadWithProgressWindow
        {
            Job (Engine& e, File out) : ThreadWithProgressWindow ("Exporting mixdown...", true, true), engine (e), file (std::move (out)) {}
            void run() override
            {
                ok = engine.renderMixdown (file, message, [this] (float p) { setProgress ((double) p); return ! threadShouldExit(); });
            }
            Engine& engine;
            File file;
            bool ok = false;
            String message;
        };

        engine.deviceManager.removeAudioCallback (&engine);
        Job job (engine, f);
        job.runThread();
        engine.deviceManager.addAudioCallback (&engine);

        AlertWindow::showMessageBoxAsync (job.ok ? MessageBoxIconType::InfoIcon : MessageBoxIconType::WarningIcon,
                                          "Export mixdown", job.message);
    }

    // ---- layout ------------------------------------------------------------------------------
    void setPianoHeight (int h)
    {
        pianoHeight = jlimit (160, jmax (160, getHeight() - kToolbarH - 160), h);
        resized();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        auto bar = r.removeFromTop (kToolbarH).reduced (8, 8);

        auto left = [&] (Component& c, int w) { c.setBounds (bar.removeFromLeft (w)); bar.removeFromLeft (6); };
        auto right = [&] (Component& c, int w) { c.setBounds (bar.removeFromRight (w)); bar.removeFromRight (6); };

        right (masterSlider, 90);
        right (exportBtn, 92);
        right (pluginsBtn, 72);
        right (settingsBtn, 138);
        right (addInstrBtn, 130);
        right (addAudioBtn, 104);

        left (fileBtn, 56);
        left (rewindBtn, 38);
        left (playBtn, 56);
        left (stopBtn, 56);
        left (recBtn, 70);
        left (metroBtn, 56);
        left (countInBtn, 76);
        left (loopBtn, 52);
        left (bpmCaption, 34);
        left (bpmLabel, 58);
        left (tapBtn, 44);
        left (sigBtn, 52);
        posLabel.setBounds (bar.removeFromLeft (jmin (240, bar.getWidth())));

        {
            auto status = r.removeFromBottom (kStatusH).reduced (8, 2);
            panicBtn.setBounds (status.removeFromRight (110));
            status.removeFromLeft (16);          // room for the activity light
            midiLabel.setBounds (status);
        }

        if (rollVisible)
        {
            roll.setBounds (r.removeFromBottom (pianoHeight));
            resizeBar.setBounds (r.removeFromBottom (6));
        }
        arrangement.setBounds (r);
    }

    void paint (Graphics& g) override
    {
        g.fillAll (ui::kBg);
        g.setColour (ui::kPanel);
        g.fillRect (0, 0, getWidth(), kToolbarH);
        g.setColour (Colours::black.withAlpha (0.5f));
        g.fillRect (0, kToolbarH - 1, getWidth(), 1);
        g.setColour (Colours::black.withAlpha (0.25f));
        g.fillRect (0, getHeight() - kStatusH, getWidth(), kStatusH);
        g.setColour (midiLit ? ui::kAccent : ui::kPanelHi);
        g.fillEllipse (12.0f, (float) getHeight() - kStatusH * 0.5f - 4.0f, 8.0f, 8.0f);
        g.setColour (ui::kDimText);
        g.setFont (11.0f);
        g.drawText ("MASTER", masterSlider.getX() - 50, masterSlider.getY(), 48, masterSlider.getHeight(), Justification::centredRight);
    }

private:
    struct ResizeBar : public Component
    {
        ResizeBar (MainComponent& o) : owner (o) { setMouseCursor (MouseCursor::UpDownResizeCursor); }
        void paint (Graphics& g) override { g.fillAll (ui::kPanelHi); }
        void mouseDown (const MouseEvent&) override { startHeight = owner.pianoHeight; }
        void mouseDrag (const MouseEvent& e) override { owner.setPianoHeight (startHeight - e.getDistanceFromDragStartY()); }
        MainComponent& owner;
        int startHeight = 0;
    };

    void showRoll (bool show)
    {
        if (rollVisible == show) return;
        rollVisible = show;
        roll.setVisible (show);
        resizeBar.setVisible (show);
        resized();
        arrangement.updateSizes();
    }

    void refreshMidiInputsText()
    {
        StringArray names;
        for (auto& d : MidiInput::getAvailableDevices())
            if (engine.deviceManager.isMidiInputDeviceEnabled (d.identifier)) names.add (d.name);
        midiInputsText = names.isEmpty() ? String ("No MIDI keyboard is switched on - open Audio/MIDI Settings")
                                         : "MIDI inputs on: " + names.joinIntoString (", ");
        updateMidiActivity (true);
    }

    void updateMidiActivity (bool force = false)
    {
        String device, text;
        uint32 stamp = 0;
        {
            const ScopedLock sl (engine.midiSniffer.cs);
            device = engine.midiSniffer.device;
            text = engine.midiSniffer.text;
            stamp = engine.midiSniffer.stamp;
        }
        const uint32 age = Time::getMillisecondCounter() - stamp;
        const bool lit = stamp != 0 && age < 250;
        String shown = midiInputsText;
        if (stamp != 0 && age < 6000)
            shown += "      Last message: " + device + " - " + text;
        if (const auto co = engine.getClockOutputNames(); co.isNotEmpty())
            shown += "      Sending clock to: " + co;
        if (const double kb = engine.midiSniffer.getClockBpm (1000); kb > 0.0)
            shown += "      Keyboard clock: " + String (kb, 1) + " BPM";
        const uint32 learned = engine.midiSniffer.learnedStamp.load();
        if (engine.midiSniffer.learning.load())
            shown = "Press the TAP TEMPO button on your MIDI keyboard now...   (Esc to cancel)";
        else if (learned != 0 && Time::getMillisecondCounter() - learned < 6000)
            shown = "Keyboard button learned: " + Engine::MidiSniffer::describeKey (engine.midiSniffer.tapKey.load())
                    + "  - every press now taps the tempo.";
        if (lit != midiLit || force || shown != midiLabel.getText())
        {
            const bool ledChanged = lit != midiLit;
            midiLit = lit;
            midiLabel.setText (shown, dontSendNotification);
            if (ledChanged) repaint (0, getHeight() - kStatusH, 30, kStatusH);
        }
    }

    void updateTitle()
    {
        if (onTitleChanged)
            onTitleChanged ("Simple DAW  -  " + (projectFile == File() ? String ("Untitled") : projectFile.getFileNameWithoutExtension())
                            + (dirty ? " *" : ""));
    }

    void changeListenerCallback (ChangeBroadcaster* source) override
    {
        if (source == &engine)
        {
            arrangement.rebuild();
            if (rollVisible && roll.getClip() == nullptr) showRoll (false);
        }
        else if (source == &engine.deviceManager)
        {
            arrangement.rebuild();      // the list of audio inputs may have changed
            saveSettings();
        }
        else
        {
            saveSettings();
        }
    }

    void timerCallback() override
    {
        engine.pollMidiRecording();
        if (++tick % 60 == 0) { engine.pollMidiDevices(); refreshMidiInputsText(); }
        pollTempoInput();
        updateMidiActivity();

        const double pos = engine.positionBeats.load();
        const double secs = jmax (0.0, pos) * 60.0 / engine.bpm.load();
        posLabel.setText (ui::formatBarBeat (pos, engine.beatsPerBar(), engine.beatUnit()) + "   " + String ((int) (secs / 60.0)) + ":" + String (secs - std::floor (secs / 60.0) * 60.0, 1).paddedLeft ('0', 4),
                          dontSendNotification);

        const bool rec = engine.recording.load();
        const bool play = engine.playing.load() && ! rec;
        if (recBtn.getToggleState() != rec) recBtn.setToggleState (rec, dontSendNotification);
        if (playBtn.getToggleState() != play) playBtn.setToggleState (play, dontSendNotification);

        arrangement.updatePlayhead();
        if (rollVisible) roll.updatePlayhead();
    }

    Engine& engine;
    ApplicationProperties& props;
    TooltipWindow tooltipWindow { this, 500 };

    TextButton fileBtn, rewindBtn, playBtn, stopBtn, recBtn, metroBtn, countInBtn, loopBtn, sigBtn;
    struct TapButton : public TextButton
    {
        void mouseDown (const MouseEvent& e) override
        {
            if (e.mods.isPopupMenu()) { if (onRightClick) onRightClick(); return; }
            TextButton::mouseDown (e);
        }
        std::function<void()> onRightClick;
    } tapBtn;
    std::vector<double> tapTimes;
    claudelink::Snapshot claudeUndo;
    File importDir;
    bool followClock = false;
    uint32 lastLearnedStamp = 0;
    TextButton addAudioBtn, addInstrBtn, settingsBtn, pluginsBtn, exportBtn;
    Label bpmCaption, bpmLabel, posLabel, midiLabel;
    TextButton panicBtn;
    bool midiLit = false;
    Slider masterSlider;

    ArrangementView arrangement;
    PianoRoll roll;
    ResizeBar resizeBar;

    ui::Selection selection;
    bool dirty = false;
    bool rollVisible = false;
    int pianoHeight = 320;
    int tick = 0;
    String midiInputsText;
    bool updateCheckRunning = false;
    File projectFile;
    OwnedArray<PluginEditorWindow> editors;
    std::unique_ptr<FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};
