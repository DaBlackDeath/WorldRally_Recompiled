// Launcher window (Windows only): opens when wrally.exe is started without arguments, edits wrally.ini
// and starts the game as "wrally.exe --play".
#pragma once

#ifdef _WIN32
int run_launcher();
// true when wrally.ini says "skip the launcher" ([launcher] skip=1) and Shift is not held
bool launcher_skipped();
#endif
