#include "MainComponent.h"

class MainWindow : public DocumentWindow
{
public:
    MainWindow (Engine& engine, ApplicationProperties& props)
        : DocumentWindow ("Simple DAW", ui::kBg, DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar (true);
        main = new MainComponent (engine, props);
        main->onTitleChanged = [this] (const String& t) { setName (t); };
        setContentOwned (main, true);
        setResizable (true, true);
        setResizeLimits (1320, 560, 4000, 3000);
        centreWithSize (1400, 860);
        setVisible (true);
        main->grabKeyboardFocus();
    }

    void closeButtonPressed() override { main->requestQuit(); }
    void saveSettings() { main->saveSettings(); }
    void openFile (const File& f) { main->loadFile (f); }

private:
    MainComponent* main = nullptr;
};

class SimpleDawApplication : public JUCEApplication
{
public:
    const String getApplicationName() override    { return "Simple DAW"; }
    const String getApplicationVersion() override { return "0.1.0"; }
    bool moreThanOneInstanceAllowed() override    { return false; }

    void initialise (const String& commandLine) override
    {
        lnf.setColourScheme (LookAndFeel_V4::getMidnightColourScheme());
        lnf.setColour (TextButton::buttonColourId, ui::kPanelHi);
        lnf.setColour (ComboBox::backgroundColourId, ui::kPanelHi);
        LookAndFeel::setDefaultLookAndFeel (&lnf);

        PropertiesFile::Options o;
        o.applicationName = "SimpleDAW";
        o.filenameSuffix = ".settings";
        o.folderName = "SimpleDAW";
        o.osxLibrarySubFolder = "Application Support";
        o.storageFormat = PropertiesFile::storeAsXML;
        props.setStorageParameters (o);

        engine = std::make_unique<Engine>();
        if (auto xml = props.getUserSettings()->getXmlValue ("knownPlugins"))
            engine->knownPlugins.recreateFromXml (*xml);

        auto saved = props.getUserSettings()->getXmlValue ("audioDeviceState");
        const auto err = engine->initAudio (saved.get());

        mainWindow = std::make_unique<MainWindow> (*engine, props);
        {
            const File f (commandLine.unquoted().trim());
            if (f.existsAsFile() && f.hasFileExtension ("sdaw")) mainWindow->openFile (f);
        }
        if (err.isNotEmpty())
            AlertWindow::showMessageBoxAsync (MessageBoxIconType::WarningIcon, "Audio device",
                                              "The audio device could not be opened:\n" + err
                                              + "\n\nOpen Audio/MIDI Settings and choose your sound card.");
    }

    void shutdown() override
    {
        if (mainWindow != nullptr) mainWindow->saveSettings();
        mainWindow.reset();
        engine.reset();
        LookAndFeel::setDefaultLookAndFeel (nullptr);
    }

    void systemRequestedQuit() override
    {
        if (mainWindow != nullptr) mainWindow->closeButtonPressed();
        else quit();
    }

private:
    LookAndFeel_V4 lnf;
    ApplicationProperties props;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION (SimpleDawApplication)
