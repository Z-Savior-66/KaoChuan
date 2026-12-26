#ifndef KEYBOARD_LISTENER_H
#define KEYBOARD_LISTENER_H

#include <string>
#include <vector>

void keyboardListener();

bool isAnyKeyPressed(const std::vector<std::string>& keys);
bool isAllKeysPressed(const std::vector<std::string>& keys);
// Remote keyboard input must not be mistaken for typing into the local editor.
bool isKeyboardKeyPressedOnDevice(const std::string& key);
bool isMouseButtonPressedOnDevice(int button);

#endif // KEYBOARD_LISTENER_H
