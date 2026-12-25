// The dialogs that ask for a name: Save preset, Save table, New folder and Rename macro.
#pragma once

#include "Context.h"

#include <functional>
#include <memory>

namespace zui {

// Opens a dialog with the cursor in the text box of that name and the box's text selected, so that
// typing replaces it, and Enter and Escape close it as its buttons say, inside a host too. (Left to
// itself JUCE gives the keyboard to the dialog's first button: what was typed went nowhere, and Enter
// took the old name.) `done` gets the number of the button that closed it.
void openDialog(std::shared_ptr<juce::AlertWindow> dialog, const juce::String& textBox, std::function<void(int button)> done);

// Asks for a macro's name and gives it to the macro as one undo step. `done` runs after a new name.
// Nothing happens once `owner`, the part that asked, is gone.
void renameMacro(Context& ctx, juce::Component& owner, int macro, std::function<void()> done);

} // namespace zui
