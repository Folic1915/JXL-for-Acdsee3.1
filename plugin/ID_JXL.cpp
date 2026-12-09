// -- ID_JXL.cpp - ACDSee Image Decoder Plug-in exports ---------------------
//
// Extremely thin shim: every IDP_* function delegates to the global
// JxlPlugin singleton. The actual logic lives in JxlPlugin.cpp.
//
// ACDSee calls these functions via GetProcAddress (matched by name,
// declared in ID_JXL.def).
//

#include "ID_PlugIn.h"
#include "JxlPlugin.h"

// The singleton JxlPlugin instance, created by IDP_Init, deleted on
// DLL_PROCESS_DETACH (see dllmain.cpp).
JxlPlugin* g_pJxlPlugin = nullptr;

// ===========================================================================
// ACDSee Image Decoder API exports
// ===========================================================================

extern "C" int __stdcall IDP_Init(ID_ClientInfo* pci)
{
    if (g_pJxlPlugin == nullptr) {
        g_pJxlPlugin = new JxlPlugin();
    }
    return IDE_OK;
}

extern "C" int __stdcall IDP_GetPlugInInfo(ID_PlugInInfo** pi)
{
    if (!g_pJxlPlugin) return IDE_Error;
    *pi = g_pJxlPlugin->GetPlugInInfo();
    return IDE_OK;
}

extern "C" int __stdcall IDP_ShowPlugInDialog(HWND hWndParent)
{
    if (!g_pJxlPlugin) return IDE_Error;
    g_pJxlPlugin->ShowPlugInDialog(hWndParent);
    return IDE_OK;
}

extern "C" int __stdcall IDP_OpenImage(ID_SourceInfo* psi, ID_StateHdl* phs)
{
    if (!g_pJxlPlugin) return IDE_Error;
    return g_pJxlPlugin->OpenImage(psi, phs);
}

extern "C" int __stdcall IDP_CloseImage(ID_StateHdl hs)
{
    if (!g_pJxlPlugin) return IDE_Error;
    return g_pJxlPlugin->CloseImage(hs);
}

extern "C" int __stdcall IDP_GetImageInfo(ID_StateHdl hs, ID_ImageInfo* pii)
{
    if (!g_pJxlPlugin) return IDE_Error;
    return g_pJxlPlugin->GetImageInfo(hs, pii);
}

extern "C" int __stdcall IDP_GetPageInfo(ID_StateHdl hs, int iPage, ID_PageInfo* ppi)
{
    if (!g_pJxlPlugin) return IDE_Error;
    return g_pJxlPlugin->GetPageInfo(hs, iPage, ppi);
}

extern "C" int __stdcall IDP_PageDecode(ID_StateHdl hs, ID_DecodeParam* pdp, ID_ImageOut* pio)
{
    if (!g_pJxlPlugin) return IDE_Error;
    return g_pJxlPlugin->PageDecode(hs, pdp, pio);
}
