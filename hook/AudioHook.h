#pragma once

#include <windows.h>

void StartHookWorker(HMODULE selfModule);
void StopHookWorker(bool processTerminating);
