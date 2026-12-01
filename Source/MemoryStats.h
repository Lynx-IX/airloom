#pragma once

// What Airloom and the computer are using right now. Windows only (elsewhere it reads as
// unknown). Include after windows.h (after CrashLog.h).
#if JUCE_WINDOWS
 #ifndef PSAPI_VERSION
  #define PSAPI_VERSION 2   // GetProcessMemoryInfo from kernel32, no extra library
 #endif
 #include <psapi.h>
#endif

namespace MemoryStats
{
    struct Reading { juce::uint64 airloom = 0, free = 0, total = 0; };

    inline Reading read()
    {
        Reading r;
       #if JUCE_WINDOWS
        MEMORYSTATUSEX status {};
        status.dwLength = sizeof (status);
        if (GlobalMemoryStatusEx (&status))
        {
            r.free = status.ullAvailPhys;
            r.total = status.ullTotalPhys;
        }
        PROCESS_MEMORY_COUNTERS_EX counters {};
        if (GetProcessMemoryInfo (GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*) &counters, sizeof (counters)))
            r.airloom = counters.PrivateUsage;
       #endif
        return r;
    }
}
