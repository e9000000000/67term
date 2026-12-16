#pragma once

#include <windows.h>

HACCEL CreateAppAccelerators();

// Runs before TranslateMessage so a locally handled Win+grave cannot become text.
class QuakeKeyFilter {
public:
    bool consume(UINT message, LPARAM keyData, bool win, bool otherModifiers, bool& summon);
private:
    bool held_ = false;
};
