#include "Dialogs.h"

namespace zui {

namespace {
// Inside a host JUCE takes a key meant for a text box as the character it types and does not say that a
// key went down. The dialog's buttons wait for that before they answer to Enter and Escape, so a key held
// as long as a person holds it did nothing there. This says it, before the buttons are asked.
struct SaysKeyWentDown final : juce::KeyListener {
    bool keyPressed(const juce::KeyPress&, juce::Component* dialog) override {
        if (auto* peer = dialog->getPeer())
            peer->handleKeyUpOrDown(true);
        return false;
    }
};
} // namespace

void openDialog(std::shared_ptr<juce::AlertWindow> dialog, const juce::String& textBox, std::function<void(int)> done) {
    juce::AlertWindow& window = *dialog;
    static SaysKeyWentDown keys;
    window.addKeyListener(&keys); // the last one added is asked first
    // The callback keeps the dialog until it has closed.
    window.enterModalState(true, juce::ModalCallbackFunction::create([dialog = std::move(dialog), done = std::move(done)](int button) { done(button); }), false);
    if (auto* box = window.getTextEditor(textBox))
        box->grabKeyboardFocus(); // which selects its text (AlertWindow::addTextEditor)
}

void renameMacro(Context& ctx, juce::Component& owner, int macro, std::function<void()> done) {
    const auto m = static_cast<std::size_t>(macro);
    const juce::String number(macro + 1), now = str(ctx.processor.macroNames()[m]);
    auto dialog = std::make_shared<juce::AlertWindow>("Rename macro", "A name for macro " + number, juce::MessageBoxIconType::NoIcon);
    dialog->addTextEditor("name", now.isEmpty() ? "Macro " + number : now);
    dialog->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    openDialog(dialog, "name", [&ctx, safe = juce::Component::SafePointer<juce::Component>(&owner), window = dialog.get(), m, number, done = std::move(done)](int button) {
        if (button != 1 || safe == nullptr)
            return;
        const std::string name = window->getTextEditorContents("name").substring(0, 32).toStdString();
        ctx.session.edit("Rename macro " + number, [&](zed::Patch& p) {
            p.macroNames[m] = name;
            return true;
        });
        done();
    });
}

} // namespace zui
