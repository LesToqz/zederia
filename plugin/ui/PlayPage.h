// The PLAY page (plan 3.9): the arpeggiator with its step lane and twelve patterns, chord memory,
// scale lock and strum, and the clip player with a piano-roll view, MIDI file import and export.
//
// The clip player opens to full screen: it then covers the page, the modulation dock and the
// keyboard, with a large piano roll that scrolls and zooms both ways (an overview of the clip, a
// ruler with the clip's markers under it, a keyboard beside the rows with its vertical zoom, a
// velocity lane) and the clip's tempo, length, Play and Stop, copying to the host and between slots.
#pragma once

#include "Shell.h"

#include <nlohmann/json_fwd.hpp>

#include <bitset>

namespace zui {

class StepLane;
class ChordEditor;
class PianoRoll;
class ClipNumber;

class PlayPage final : public Page, public juce::FileDragAndDropTarget {
public:
    explicit PlayPage(Context& ctx);
    ~PlayPage() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    bool reveal(const juce::String& module) override;
    void structureChanged() override;
    void applySimpleView() override;
    void saveState(nlohmann::json& state) const override;
    void loadState(const nlohmann::json& state) override;

    // Full screen: the clip player over the page, the dock and the keyboard.
    bool fullScreen() const override { return full_; }
    void setFullScreen(bool on);
    bool exitFullScreen() override;
    // The clip player's transport, as FL Studio's: Play starts from the piano roll's playhead marker
    // and, pressed while the clip plays, stops it, the marker staying where playing began; Stop
    // stops too, and with nothing playing puts the marker back at the clip's start.
    void togglePlay();
    void stopPlay();
    // The playhead marker, in beats of the clip: where Play starts and pasted notes go.
    double playhead() const;
    void setPlayhead(double beat);
    // What the corner of the piano roll says: the note and the place under the pointer ("G#5 1.2.3"),
    // or where the playhead stands.
    juce::String pointerText() const;

    // Copy notes and Paste notes (and Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+B in the piano roll): the selected
    // notes, or all of them, to a clipboard every piano roll in the process shares; pasted at the
    // playhead. `message` says what happened. A paste takes the latest copy, wherever it was made: here,
    // as a Standard MIDI File on the system clipboard, or with Ctrl+C in FL Studio's piano roll, whose notes
    // are then asked of FL and come a moment later (ui/HostPianoRoll.h).
    bool copyNotes(juce::String& message, bool cut = false);
    bool pasteNotes(juce::String& message);
    bool pasteAtPlayhead(); // the same, saying in the help strip what happened
    // Paste clip: the chosen slot's clip replaced by the latest copy: a clip, or the notes of a MIDI file or
    // of FL Studio's piano roll. `message` is empty when the paste shows by itself.
    bool pasteClip(juce::String& message);
    // Ctrl+C or Ctrl+X in the host's window `focus`, whichever page shows (ui/HostKeys.h): in FL Studio's
    // piano roll it is the latest copy from then on.
    static void hostCopied(char key, void* focus);
    // An editing key for the piano roll, from the keyboard hook inside a host (ui/HostKeys.h), as a
    // juce::KeyPress code: true when the roll takes it, and then it acts on it asynchronously (a held
    // arrow again with each repeat).
    bool rollKey(int keyCode, bool ctrl, bool shift, bool repeat);

    int clipSlot() const;  // 0..7
    int patternSlot() const; // 0..11
    // The clip in the chosen slot as the document holds it, read again only when it changed.
    const zed::Clip& clip() const;
    juce::Component& pianoRoll();
    // The menu a right click opens on a marker, or on an empty place in the ruler or in the strip of markers
    // under it (public for the tests).
    juce::PopupMenu markerMenu(juce::Point<float> inPianoRoll);
    juce::Component& stepLane();
    juce::Component& clipCard();
    bool importClipFile(const juce::File& file, juce::String& error);
    // What the piano roll shows, and a view to show, for agents (AgentLink::Window): beats, keys and pixels, as
    // the server's clip_player tool takes them. A view that scrolls or zooms opens full screen. canShow says
    // whether a view can be, and what is wrong with it; showView is for a page that shows.
    void describeView(nlohmann::json& state) const;
    static bool canShow(const nlohmann::json& view, std::string& error);
    void showView(const nlohmann::json& view);
    // The clip as a MIDI file: Export MIDI with its markers (as MIDI's own marker events), Drag to host
    // without, as Copy to DAW: a host's piano roll takes the notes.
    bool exportClipFile(const juce::File& file, bool markers = true);
    // Copy clip: the clip on the system clipboard, for Paste clip (another slot, another Zederia)
    // and for hosts. `message` says what happened.
    bool copyClip(juce::String& message);
    // Copy to DAW: the clip on the system clipboard as Copy clip puts it, for any host or folder to
    // paste, and in FL Studio in the piano roll of Zederia's own channel (ui/HostPianoRoll.h): FL shows
    // it on that channel, and the clip is added to the notes there asynchronously.
    bool copyClipForHost(juce::String& message);
    // Ctrl+V, C or X in the host's window `focus` (ui/HostKeys.h). In FL Studio's piano roll a Ctrl+V
    // adds the clip copied last to the notes there (asynchronously), while the clipboard still holds that copy;
    // a copy made in the piano roll gives FL its own paste back. True takes the key from the host.
    bool hostClipboardKey(char key, void* focus);
    // The file a clip goes out as (Drag to host, Copy to DAW): named after the clip.
    juce::File clipFile() const;
    void mouseDrag(const juce::MouseEvent& e) override; // dragging the clip out to the host
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    void layoutClips(juce::Rectangle<int> body);
    juce::String clipLine() const; // the chosen clip in a line, beside its controls
    // The chosen clip on the clipboard at once as Zederia's text, a Standard MIDI File and its MIDI
    // file (ui/FileClipboard.h). False when it is empty or the clipboard could not take it.
    bool putClipOnClipboard();
    void pasteInto(void* pianoRoll, int waitedMs);
    void dropWhenShown(const juce::String& where, int attempt);
    bool fetchHostNotes(std::function<void(PlayPage&)> paste, juce::String& message);
    bool dropCopy(void* pianoRoll, const juce::String& where);
    bool dropping_ = false; // a drop on FL Studio's piano roll is under way (FL runs its message loop in it)

    // The clip last put on the clipboard, as it was then: what a Ctrl+V in FL Studio's piano roll
    // drops there.
    struct HostCopy {
        std::uint32_t sequence = 0; // the clipboard's after the copy; 0: nothing to paste
        std::vector<std::uint8_t> midi;
        juce::File file;
        int slot = 0, notes = 0;
    };
    HostCopy hostCopy_;

    Parts parts_;
    std::unique_ptr<Card> arp_, chords_, clips_;
    std::unique_ptr<StepLane> lane_;
    std::unique_ptr<ChordEditor> chordEditor_;
    std::unique_ptr<PianoRoll> roll_;
    std::vector<FlowItem> arpItems_, chordItems_, clipItems_;
    Segmented* clipTabs_ = nullptr; // the clip slot, 1 to 8
    Caption* clipInfo_ = nullptr;
    Button *fullButton_ = nullptr, *playButton_ = nullptr, *stopButton_ = nullptr;
    Button *importButton_ = nullptr, *exportButton_ = nullptr, *quantizeButton_ = nullptr, *clearButton_ = nullptr;
    Button *copyHostButton_ = nullptr, *copyClipButton_ = nullptr, *pasteClipButton_ = nullptr;
    Button *copyNotesButton_ = nullptr, *pasteNotesButton_ = nullptr, *snapButton_ = nullptr;
    Toggle *loop_ = nullptr, *midiOut_ = nullptr, *midiThru_ = nullptr, *sync_ = nullptr;
    ClipNumber *tempo_ = nullptr, *bars_ = nullptr;
    std::vector<juce::Component*> fullOnly_; // parts that show in full screen only
    std::unique_ptr<juce::Component> ticker_;
    mutable zed::Clip clipCache_;
    mutable int cacheSlot_ = -1, cacheGeneration_ = -1;
    int seenSlot_ = -1, seenGeneration_ = -1, seenPlay_ = -1;
    std::bitset<8> filled_; // the slots whose clips have notes
    juce::Component* dragButton_ = nullptr;
    bool draggingOut_ = false;
    bool full_ = false;
};

} // namespace zui
