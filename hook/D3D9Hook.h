#pragma once

#include <windows.h>

struct MadeInHeavenShared;

void InitD3D9Hooks(MadeInHeavenShared* shm);
void PollD3D9Hooks();
void ShutdownD3D9Hooks();
