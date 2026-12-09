// -- dllmain.cpp - DLL entry point ----------------------------------------
//
// DLL_PROCESS_ATTACH: saves the module handle for resource loading.
// DLL_PROCESS_DETACH: cleans up the global JxlPlugin singleton.
//

#include <windows.h>
#include "JxlPlugin.h"

extern JxlPlugin* g_pJxlPlugin;

BOOL APIENTRY DllMain(HMODULE hModule,
                      DWORD   ul_reason_for_call,
                      LPVOID  lpReserved)    // unused
{
    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        JxlPlugin::g_hModule = hModule;
        break;

    case DLL_PROCESS_DETACH:
        delete g_pJxlPlugin;
        g_pJxlPlugin = nullptr;
        break;
    }

    return TRUE;
}
