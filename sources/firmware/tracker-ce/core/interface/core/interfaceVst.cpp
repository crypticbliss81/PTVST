// VST mode: this Tracker becomes the controller of the PTVST plugin.
//
// The buttons, pads and the encoder no longer act on this Tracker; their
// presses go over USB MIDI to the computer. There is no audio: the USB device
// is MIDI only, under its own identity "Tracker VST" (VID 0x1209, PID 0x0008).
// On request of the plugin the card becomes a drive of the computer next to
// MIDI ("storage open"), and back ("storage close"); each change makes the
// Tracker sign on to the computer anew, so MIDI is gone for a moment.
//
// Tracker -> computer
//   channel 1  note on/off  = button 0-32 (the index of interfaceDefs.h)
//   channel 2  note on/off  = pad 0-47 (row by row, 12 per row, top left first)
//   channel 3  CC 1         = encoder, 64 + counts (in steps of at most 63)
// Computer -> Tracker
//   channel 2  note on      = pad light, note = pad 0-47, velocity = brightness
//                             1-31 (higher values are 31; 0 = off)
//   channel 2  note off     = pad light off
//   channel 2  CC 123       = all pad lights off
// Commands, computer -> Tracker, as system exclusive: F0 7D 50 56 <command> F7
// (7D is the ID for non-commercial use, 50 56 are "PV" for PTVST):
//   01  VST mode on (also taken in normal mode, from Config > USB > VST mode)
//   02  VST mode off, as Power
//   03  storage open: the card becomes a drive of the computer
//   04  storage close: the card is the Tracker's again
//   05  state, nothing else
// Answers, Tracker -> computer, as a short message: channel 16 CC 0x60 + command,
// value = status * 8 + flags
//   status  0 done, 1 busy (recording or a file operation), 4 no card,
//           5 not in VST mode
//   flags   bit 0 VST mode, bit 1 storage open, bit 2 card inserted
// The answer to 05 is followed by channel 16 CC 0x6F = 1, the version of this
// protocol. CC 0x60 is sent by the Tracker by itself when the card is inserted
// or taken out in VST mode. An answer sent just before the Tracker signs on
// anew can get lost: after that the plugin asks with 05.
// The power button leaves the mode, and so does unplugging the cable.

#include "core/interface.h"

#include "Platform.h"
#include "VoiceStreamManager.h"
#include "display.h"
#include "fileManager.h"
#include "log.h"
#include "mtConfig.h"
#include "mtSequencer.h"

#include <string.h>

namespace
{
constexpr uint8_t kButtonsChannel = 1;
constexpr uint8_t kPadsChannel = 2;
constexpr uint8_t kControlsChannel = 3;
constexpr uint8_t kEncoderCc = 1;
constexpr uint8_t kAllLightsOffCc = 123;
constexpr int kPadCount = 48;
constexpr int kMaxBrightness = 31;

constexpr uint8_t kHeader[] = { 0xF0, 0x7D, 0x50, 0x56 };
constexpr uint8_t kAnswerChannel = 16;
constexpr uint8_t kAnswerCc = 0x60; // + command
constexpr uint8_t kVersionCc = 0x6F;
constexpr uint8_t kProtocolVersion = 1;

enum Command : uint8_t
{
    kStateChanged = 0x00,
    kVstOn = 0x01,
    kVstOff = 0x02,
    kStorageOpen = 0x03,
    kStorageClose = 0x04,
    kState = 0x05,
};

enum Status : uint8_t
{
    kDone = 0,
    kBusy = 1,
    kNoCard = 4,
    kNotInVstMode = 5,
};

// After a new sign-on, the computer needs a moment to set the device up; the
// mode ends only once it has been up and the cable is gone for this long.
constexpr uint32_t kDetachedLimitMs = 1500;

const char* vstTitle = "VST mode";
const char* vstDescription = {
    "The buttons, pads and the encoder of this Tracker now control the PTVST plugin on the "
    "computer. The plugin opens and closes the card as a drive. Press Power to leave this mode."
};
char vstStatusText[64];

// Filled by the MIDI callback, taken by the interface's update: the commands
// do file and USB work that does not belong inside the MIDI driver.
bool commandPending = false;
uint8_t pendingCommand = 0;

UsbMidi* vstMidi()
{
    return mtInterface.getPlatform()->getUsbMidi();
}

void sendPress(uint8_t channel, uint8_t index, bool pressed)
{
    if (pressed)
    {
        vstMidi()->sendNoteOn(index, 127, channel);
    }
    else
    {
        vstMidi()->sendNoteOff(index, 64, channel);
    }
}

void buttonsTap(uint8_t index, bool pressed)
{
    sendPress(kButtonsChannel, index, pressed);
}

void padsTap(uint8_t index, bool pressed)
{
    sendPress(kPadsChannel, index, pressed);
}

void encoderTap(int counts)
{
    while (counts != 0)
    {
        int step = counts > 63 ? 63 : (counts < -63 ? -63 : counts);
        vstMidi()->sendControlChange(kEncoderCc, (uint8_t)(64 + step), kControlsChannel);
        counts -= step;
    }
}

void allPadLightsOff()
{
    Leds* leds = mtInterface.getPlatform()->getLeds();
    for (int i = 0; i < kPadCount; i++)
    {
        leds->setLed(i, false, 0);
    }
}
} // namespace

void handleVstSysEx(const uint8_t* data, uint16_t length, bool complete)
{
    if (!complete || length != 6 || memcmp(data, kHeader, sizeof(kHeader)) != 0 ||
        data[5] != 0xF7 || commandPending)
    {
        return;
    }
    pendingCommand = data[4];
    commandPending = true;
}

//=================================================================================================
//============================ ENTERING AND LEAVING ===============================================
//=================================================================================================
bool Interface::isVstMode() const
{
    return specialScreenMode == vstScreenMode;
}

bool Interface::isVstStorageOpen() const
{
    return vstSharesCard;
}

bool Interface::setVstMode(bool enable)
{
    if (enable == isVstMode() || operatingMode != mtOperatingModeRun)
    {
        return isVstMode();
    }

    Usb* usb = platform->getUsb();

    if (enable)
    {
        if (specialScreenMode == usbStorageScreenMode)
        {
            ip->unblockAllInputs();
            handleFileTransferMode(0);
        }

        // Nothing of this Tracker may keep playing while it only passes its
        // controls on.
        if (sequencer.getSeqState() != Sequencer::SEQ_STATE_STOP || sequencer.isRec())
        {
            sequencer.stop();
        }
        sequencer.stopManualNotes();

        // Everything that is still to be saved goes to the card now, so that
        // the plugin finds the project as it is when it opens the drive.
        bool card = fileSystem->isSdCardInserted();
        if (card && !newFileManager.flushWorkspaceSave())
        {
            return false;
        }

        if (specialScreenMode == noSdCardScreenMode)
        {
            hideDisplayNoSdCard();
        }
        uint8_t state = 0;
        interfaceEnvents(eventToggleActiveModule, 0, 0, &state);
        if (card)
        {
            updateConfig(true); // closing the module may have queued more to save
            newFileManager.flushWorkspaceSave();
        }

        display.destroyModulesControls();
        showDisplayVstMode();
        specialScreenMode = vstScreenMode;

        platform->getButtons()->setRawTap(buttonsTap);
        platform->getPads()->setRawTap(padsTap);
        platform->getEncoder()->setRawTap(encoderTap);
        allPadLightsOff();
        LOG("VST mode on");
    }
    else
    {
        closeVstStorage();
        platform->getButtons()->setRawTap(nullptr);
        platform->getPads()->setRawTap(nullptr);
        platform->getEncoder()->setRawTap(nullptr);
        allPadLightsOff();
        LOG("VST mode off");

        vstTitleControl = -1;
        vstTextControl = -1;
        vstStatusControl = -1;
        if (fileSystem->isSdCardInserted())
        {
            activateInterface(); // also ends the special screen
        }
        else
        {
            display.destroyModulesControls();
            specialScreenMode = specialScreenModeDisabled;
            activateNoSdScreen();
        }
    }

    usb->setClassState(Usb::ClassType::kStorage, false);
    usb->setClassState(Usb::ClassType::kVst, enable);
    usb->reset();
    vstWasAttached = false;
    vstDetachedTimer = 0;

    return isVstMode();
}

bool Interface::setVstStorage(bool open)
{
    if (!isVstMode())
    {
        return false;
    }
    if (open == vstSharesCard)
    {
        return true;
    }

    if (open)
    {
        if (!fileSystem->isSdCardInserted())
        {
            return false;
        }
        // As for USB storage mode: nothing may stream from the card while the
        // computer writes to it, and nothing may be saved meanwhile.
        if (newFileManager.getStatus() != fmIdle ||
            newFileManager.getCurrentOperation() != fmNoOperation ||
            !newFileManager.flushWorkspaceSave())
        {
            return false;
        }
        newFileManager.setWorkspaceSaveSuspended(true);
        voiceStreamManager.setSuspended(true);
        vstSharesCard = true;
        LOG("VST mode: storage open");
    }
    else
    {
        closeVstStorage();
    }

    Usb* usb = platform->getUsb();
    usb->setClassState(Usb::ClassType::kStorage, open);
    usb->reset();
    vstWasAttached = false;
    vstDetachedTimer = 0;
    refreshDisplayVstMode();
    return true;
}

// Takes the card back from the computer, without signing on anew.
void Interface::closeVstStorage()
{
    if (!vstSharesCard)
    {
        return;
    }
    vstSharesCard = false;

    // The computer may have changed the card: what the filesystem driver and
    // sample streaming remember about it can be wrong.
    if (fileSystem->isSdCardInserted() && fileSystem->remount())
    {
        voiceStreamManager.rebindAllInstrumentStreamFiles();
    }
    voiceStreamManager.setSuspended(false);
    newFileManager.setWorkspaceSaveSuspended(false);
    interfaceGlobals.refreshFileExplorer = true;
    LOG("VST mode: storage closed");
}

// Called from update(): ends the mode when the cable is gone, and carries out
// what the plugin asked for.
void Interface::updateVstMode()
{
    if (isVstMode())
    {
        if (platform->getUsb()->isAttached())
        {
            vstWasAttached = true;
            vstDetachedTimer = 0;
        }
        else if (vstWasAttached && vstDetachedTimer > kDetachedLimitMs)
        {
            LOG("VST mode: cable gone");
            setVstMode(false);
        }
    }

    if (!commandPending)
    {
        return;
    }
    uint8_t command = pendingCommand;
    commandPending = false;

    uint8_t status = kDone;
    if (operatingMode != mtOperatingModeRun)
    {
        status = kBusy;
    }
    else
    {
        switch (command)
        {
            case kVstOn:
                if (sequencer.isRec() || !setVstMode(true))
                {
                    status = kBusy;
                }
                break;
            case kVstOff: setVstMode(false); break;
            case kStorageOpen:
                if (!isVstMode())
                {
                    status = kNotInVstMode;
                }
                else if (!fileSystem->isSdCardInserted())
                {
                    status = kNoCard;
                }
                else if (!setVstStorage(true))
                {
                    status = kBusy;
                }
                break;
            case kStorageClose:
                if (!isVstMode())
                {
                    status = kNotInVstMode;
                }
                else
                {
                    setVstStorage(false);
                }
                break;
            case kState: break;
            default: return; // not ours
        }
    }
    sendVstState(command, status);
}

void Interface::sendVstState(uint8_t command, uint8_t status)
{
    uint8_t flags = (isVstMode() ? 1 : 0) | (vstSharesCard ? 2 : 0) |
                    (fileSystem->isSdCardInserted() ? 4 : 0);
    vstMidi()->sendControlChange(kAnswerCc + command, (uint8_t)((status << 3) | flags), kAnswerChannel);
    if (command == kState)
    {
        vstMidi()->sendControlChange(kVersionCc, kProtocolVersion, kAnswerChannel);
    }
}

void Interface::sendVstState()
{
    sendVstState(kStateChanged, kDone);
}

//=================================================================================================
//============================ MIDI FROM THE PLUGIN ===============================================
//=================================================================================================
// Pad lights; everything else that comes in over MIDI is left alone in VST mode.
void Interface::handleVstNote(uint8_t channel, uint8_t note, uint8_t velocity)
{
    if (channel != kPadsChannel || note >= kPadCount)
    {
        return;
    }
    int brightness = velocity > kMaxBrightness ? kMaxBrightness : velocity;
    platform->getLeds()->setLed(note, brightness > 0, brightness);
}

void Interface::handleVstControlChange(uint8_t channel, uint8_t number, uint8_t value)
{
    (void)value;
    if (channel == kPadsChannel && number == kAllLightsOffCc)
    {
        allPadLightsOff();
    }
}

//=================================================================================================
//============================ VST SCREEN =========================================================
//=================================================================================================
void Interface::showDisplayVstMode()
{
    strControlProperties prop;
    prop.x = 400;
    prop.y = 200;
    prop.w = 240;
    prop.h = 25;
    prop.colors = display.getTheme().noSdInfoTextColors;
    prop.style = (controlStyleCenterY | controlStyleCenterX | controlStyleShow);
    prop.text = vstTitle;
    vstTitleControl = display.createControl<cSimpleText>(&prop);
    display.refreshControl(vstTitleControl);

    prop.style = controlStyleFont1 | controlStyleShow;
    prop.colors = display.getTheme().configItemEditorTextLabelColors;
    prop.value = 3;
    prop.x = 100;
    prop.y = 260;
    prop.w = 600;
    prop.h = 100;
    prop.text = vstDescription;
    vstTextControl = display.createControl<cTextBox>(&prop);
    display.refreshControl(vstTextControl);

    prop.x = 400;
    prop.y = 400;
    prop.w = 600;
    prop.h = 25;
    prop.value = 0;
    prop.colors = display.getTheme().noSdInfoTextColors;
    prop.style = (controlStyleCenterY | controlStyleCenterX | controlStyleShow);
    prop.text = vstStatusText;
    vstStatusText[0] = 0;
    vstStatusControl = display.createControl<cSimpleText>(&prop);
    refreshDisplayVstMode();
}

void Interface::refreshDisplayVstMode()
{
    if (!isVstMode() && vstStatusControl == -1)
    {
        return;
    }
    const char* text = !fileSystem->isSdCardInserted() ? "No card"
                       : vstSharesCard                 ? "Card: open on the computer"
                                                       : "Card: on the Tracker";
    strncpy(vstStatusText, text, sizeof(vstStatusText) - 1);
    vstStatusText[sizeof(vstStatusText) - 1] = 0;
    display.setControlText(vstStatusControl, vstStatusText);
    display.refreshControl(vstStatusControl);
}
