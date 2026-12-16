//
//  TextInput.h
//  mzgl
//
//  Cross-platform text input. A TextInputReceiver is a focusable target (e.g. a
//  search field) that receives typed text from the platform's keyboard — the
//  software keyboard on iOS/Android, the hardware keyboard on mac/desktop.
//
//  Focus/dismiss via Graphics::showKeyboard(receiver) / Graphics::hideKeyboard().
//  Platform key/IME code delivers edits through EventDispatcher::textInput() etc.
//

#pragma once
#include <string>

class TextInputReceiver {
public:
	virtual ~TextInputReceiver() {}

	// Current text — used to seed a native text buffer (e.g. the hidden iOS
	// UITextField) when the keyboard is shown.
	virtual std::string getText() const = 0;

	// The native text buffer is authoritative (iOS/Android IME, autocorrect,
	// dictation): replace the whole string. Called on every editing change.
	virtual void setText(const std::string &utf8) = 0;

	// Character-at-a-time editing, for platforms whose hardware keyboards
	// deliver individual key events rather than owning a text buffer (mac/glfw).
	virtual void insertText(const std::string &utf8) = 0;
	virtual void deleteBackward()					 = 0;

	// Caret editing on those same platforms. Optional: a receiver that keeps its
	// caret at the end can ignore them.
	enum class CaretMove { Left, Right, Start, End };
	virtual void moveCaret(CaretMove move) {}
	virtual void deleteForward() {}

	// The same caret keys with shift held: the caret moves, the other end of
	// the selection stays put. A receiver without selection just moves.
	virtual void moveCaretSelecting(CaretMove move) { moveCaret(move); }

	// Cmd/ctrl + A, C, X, V on a hardware keyboard. (iOS/Android have their
	// native text buffer and its own menus for these.)
	enum class EditCommand { SelectAll, Copy, Cut, Paste };
	virtual void editCommand(EditCommand command) {}

	// Return / Enter / done pressed on the keyboard.
	virtual void onTextDone() {}

	// Tab (or shift-tab, backwards == true) pressed on a hardware keyboard. A
	// receiver that sits in a form moves focus to its neighbour here; the
	// default swallows the key.
	virtual void onTextTab(bool backwards) {}

	// Up or down arrow on a hardware keyboard. A single-line field has nowhere to move the caret,
	// so a receiver can take it as leaving for what's above / below (a search box's results); the
	// default swallows the key.
	virtual void onTextArrow(bool down) {}

	// Hint shown when empty (forwarded to native fields where applicable).
	virtual std::string getPlaceholder() const { return ""; }
};
