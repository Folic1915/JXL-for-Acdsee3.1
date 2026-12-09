// -- JxlPlugin - ACDSee Image Decoder Plug-in implementation ---------------
//
// Each method corresponds to one ACDSee IDP_* function call. The decoder
// state (a JxlDecoder*) is passed between calls via the opaque ID_StateHdl.
//
// +=========================================================================+
// |  Registry side-effects (on construction)                                |
// |  1. ViewerSharpen = 0 - kept from WebP plug-in (harmless for stills)     |
// |  2. ViewerSSReadAhead = 0 - avoid OOM in 32-bit process                 |
// |  3. .jxl -> Explorer icon registration (HKCU overlay)                   |
// +=========================================================================+
//

#include "JxlPlugin.h"
#include <windows.h>
#include <shlobj.h>
#include <cstring>
#include <cstdio>
#include "res/resource.h"
#include "JxlDecoder.h"

HMODULE JxlPlugin::g_hModule = nullptr;

// ===========================================================================
// Helper: write REG_SZ only if the value differs (avoids unnecessary
// Explorer icon cache invalidation and registry churn).
// ===========================================================================

static bool SetRegStringIfChanged(HKEY root, const char* subKey, const char* value)
{
    char existing[MAX_PATH + 16] = {0};
    DWORD size = sizeof(existing);
    LONG r = RegGetValueA(root, subKey, NULL, RRF_RT_REG_SZ, NULL, existing, &size);
    if (r == ERROR_SUCCESS && strcmp(existing, value) == 0) {
        return false;  // already set, no change
    }

    HKEY hKey;
    if (RegCreateKeyExA(root, subKey, 0, NULL, REG_OPTION_NON_VOLATILE,
                        KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS) {
        return false;
    }
    RegSetValueExA(hKey, NULL, 0, REG_SZ, (const BYTE*)value, (DWORD)(strlen(value) + 1));
    RegCloseKey(hKey);
    return true;
}

// ===========================================================================
// Helper: register the plug-in's icon for .jxl files in Explorer.
// Icon is shipped inside the plug-in DLL (resource IDI_ICON_JXL).
// ===========================================================================

static void RegisterJXLIcon()
{
    char path[MAX_PATH];
    if (!GetModuleFileNameA(JxlPlugin::g_hModule, path, MAX_PATH))
        return;

    char iconRef[MAX_PATH + 16];
    snprintf(iconRef, sizeof(iconRef), "%s,-%d", path, IDI_ICON_JXL);

    bool changed = false;

    char progID[128] = {0};
    DWORD size = sizeof(progID);
    if (RegGetValueA(HKEY_CLASSES_ROOT, ".jxl", NULL, RRF_RT_REG_SZ, NULL, progID, &size) == ERROR_SUCCESS) {
        // Existing ProgID - overlay its DefaultIcon in HKCU
        char keyPath[256];
        snprintf(keyPath, sizeof(keyPath), "Software\\Classes\\%s\\DefaultIcon", progID);
        changed |= SetRegStringIfChanged(HKEY_CURRENT_USER, keyPath, iconRef);
    } else {
        // No ProgID exists - create a minimal one
        changed |= SetRegStringIfChanged(HKEY_CURRENT_USER, "Software\\Classes\\.jxl", "JXL.Image");
        changed |= SetRegStringIfChanged(HKEY_CURRENT_USER, "Software\\Classes\\JXL.Image\\DefaultIcon", iconRef);
    }

    if (changed) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    }
}

// ===========================================================================
// Helper: set a REG_DWORD value to 0 if it isn't already 0.
// ===========================================================================

static void SetRegDWordZero(const char* subKey, const char* valueName)
{
    HKEY hKey;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, subKey, 0,
                      KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return;

    DWORD current = 0, type = 0, size = sizeof(current);
    LONG r = RegQueryValueExA(hKey, valueName, NULL, &type, (LPBYTE)&current, &size);
    if (r != ERROR_SUCCESS || type != REG_DWORD || current != 0) {
        DWORD zero = 0;
        RegSetValueExA(hKey, valueName, 0, REG_DWORD, (const BYTE*)&zero, sizeof(zero));
    }
    RegCloseKey(hKey);
}

// ===========================================================================
// Construction
// ===========================================================================

JxlPlugin::JxlPlugin()
:   m_FormatInfo {
        .dwFlags     = 0,
        .dwID        = MAKE_FORMATID('J', 'X', 'L', ' '),
        .szName      = "JPEG XL Image",
        .szNameShort = "JXL",
        .pszExtList  = (char*)"JXL\0\0",    // double-null terminated list
        .szDefExt    = "JXL",
        .color       = RGB(210, 255, 255),
        .iIcon       = 0,
        .pszMimeType = NULL,
    },
    m_PlugInInfo {
        .dwFlags   = 0,
        .nVersion  = ID_VERSION,
        .szTitle   = "JPEG XL Image Codec",
        .iIcon     = 0,
        .nFormats  = 1,
        .pFormatInfo = &m_FormatInfo,
    }
{
    // -- ACDSee workarounds (registry) --------------------------------------
    SetRegDWordZero("Software\\ACD Systems\\ACDSee Pro\\50", "ViewerSharpen");
    SetRegDWordZero("Software\\ACD Systems\\ACDSee Pro\\50", "ViewerSSReadAhead");

    RegisterJXLIcon();
}

// ===========================================================================
// OpenImage - called by ACDSee to open a JXL file
// ===========================================================================

int JxlPlugin::OpenImage(ID_SourceInfo* psi, ID_StateHdl* phs)
{
    if (!psi || !phs) {
        DebugJxlTrace("JxlPlugin::OpenImage: psi or phs is NULL -> IDE_InvalidParam");
        return IDE_InvalidParam;
    }

    DebugJxlTrace("JxlPlugin::OpenImage: dwFlags=0x%lX pszFN=%s pBuf=%p dwLen=%lu pfFillBuffer=%p",
                  psi->dwFlags,
                  psi->pszFN ? psi->pszFN : "(null)",
                  psi->pBuf, psi->dwLen,
                  psi->pfFillBuffer);

    // ---- Cheap sanity checks (before touching the data) -------------------
    if (!psi->pBuf || psi->dwLen == 0) {
        DebugJxlTrace("JxlPlugin::OpenImage: empty pBuf/dwLen -> IDE_UnknownFormat");
        return IDE_UnknownFormat;
    }
    if (psi->dwLen > JxlDecoder::MaxInputBytes) {
        DebugJxlTrace("JxlPlugin::OpenImage: dwLen=%lu too large -> IDE_TooBig", psi->dwLen);
        return IDE_TooBig;
    }

    // ---- Zero-cost signature probe (THE archive performance fix) ----------
    // ACDSee probes every virtual file inside ZIP/RAR by calling every plug-in's
    // OpenImage, regardless of extension. Bail out on non-JXL data *before*
    // pfFillBuffer / allocation / decoder creation, so browsing an archive
    // full of non-JXL files costs a handful of byte comparisons, not a full
    // decompress + copy per file.
    if (psi->dwLen >= 2) {
        const size_t probeLen = psi->dwLen < 16 ? psi->dwLen : 16;
        const JxlDecoder::JxlSigCheck sig =
            JxlDecoder::checkSignature(psi->pBuf, probeLen);
        if (sig == JxlDecoder::JxlSigCheck::Invalid) {
            DebugJxlTrace("JxlPlugin::OpenImage: signature INVALID -> IDE_UnknownFormat (fast reject)");
            return IDE_UnknownFormat;
        }
    }

    // Fill the entire buffer if this is a virtual file (e.g. JXL inside ZIP)
    if ((psi->dwFlags & SIF_VIRTUALFILENAME) && psi->pfFillBuffer && psi->dwLen > 0) {
        DWORD dwNewPos = 0;
        if (!psi->pfFillBuffer(psi->pParam, psi->dwLen, &dwNewPos) || dwNewPos < psi->dwLen) {
            DebugJxlTrace("JxlPlugin::OpenImage: pfFillBuffer FAILED (%lu/%lu) -> IDE_CorruptData",
                          dwNewPos, psi->dwLen);
            return IDE_CorruptData;
        }
    }

    JxlDecoder* decoder = new (std::nothrow) JxlDecoder;
    if (!decoder) {
        DebugJxlTrace("JxlPlugin::OpenImage: new JxlDecoder FAILED -> IDE_FatalError");
        return IDE_FatalError;
    }

    // Only parse the header here. The expensive pixel decode is deferred to
    // PageDecode, where we know whether ACDSee wants a thumbnail or full size.
    if (!decoder->setInput({ psi->pBuf, psi->dwLen })) {
        DebugJxlTrace("JxlPlugin::OpenImage: setInput() FAILED -> IDE_UnknownFormat");
        delete decoder;
        return IDE_UnknownFormat;
    }

    *phs = decoder;
    DebugJxlTrace("JxlPlugin::OpenImage: -> hs=%p header %dx%d (pixels deferred)",
                  *phs, decoder->getWidth(), decoder->getHeight());
    return IDE_OK;
}

// ===========================================================================
// GetImageInfo - image-level metadata (static, single page)
// ===========================================================================

int JxlPlugin::GetImageInfo(ID_StateHdl hs, ID_ImageInfo* pii)
{
    DebugJxlTrace("JxlPlugin::GetImageInfo: hs=%p", hs);
    if (!hs) {
        DebugJxlTrace("JxlPlugin::GetImageInfo: hs is NULL -> IDE_InvalidParam");
        return IDE_InvalidParam;
    }

    JxlDecoder* decoder = static_cast<JxlDecoder*>(hs);
    if (decoder->getFrameCount() == 0) {
        DebugJxlTrace("JxlPlugin::GetImageInfo: frameCount==0 -> IDE_CorruptData");
        return IDE_CorruptData;
    }

    pii->dwFlags    = 0;   // no animation / no multipage (static only)
    pii->dwFormatID = MAKE_FORMATID('J', 'X', 'L', ' ');
    pii->si.cx      = decoder->getWidth();
    pii->si.cy      = decoder->getHeight();
    pii->nBPS       = decoder->getBitsPerSample();
    pii->nSPP       = decoder->hasAlpha() ? 4 : 3;
    pii->nPages     = 1;

    return IDE_OK;
}

// ===========================================================================
// GetPageInfo - per-page metadata (single page, no delay)
// ===========================================================================

int JxlPlugin::GetPageInfo(ID_StateHdl hs, int iPage, ID_PageInfo* ppi)
{
    DebugJxlTrace("JxlPlugin::GetPageInfo: hs=%p iPage=%d", hs, iPage);
    if (!hs) {
        DebugJxlTrace("JxlPlugin::GetPageInfo: hs is NULL -> IDE_InvalidParam");
        return IDE_InvalidParam;
    }

    JxlDecoder* decoder = static_cast<JxlDecoder*>(hs);
    if (iPage < 0 || iPage >= 1) {
        DebugJxlTrace("JxlPlugin::GetPageInfo: iPage=%d out of range -> IDE_NoPage", iPage);
        return IDE_NoPage;
    }

    ppi->dwFlags  = decoder->hasAlpha() ? (PPF_RGB | PPF_ALPHA) : PPF_RGB;
    ppi->nSPP     = decoder->hasAlpha() ? 4 : 3;
    ppi->si.cx    = decoder->getWidth();
    ppi->si.cy    = decoder->getHeight();
    ppi->nBPS     = decoder->getBitsPerSample();
    ppi->nDelay   = 0;
    ppi->szTitle[0] = 0;

    return IDE_OK;
}

// ===========================================================================
// PageDecode - decode a frame and return it as a DIB (HGLOBAL)
// ===========================================================================
//
// Output is a 24-bit bottom-up BMP DIB (BITMAPINFOHEADER + pixel data).
// The caller (ACDSee) owns the HGLOBAL and will GlobalFree() it.

int JxlPlugin::PageDecode(ID_StateHdl hs, ID_DecodeParam* pdp, ID_ImageOut* pio)
{
    if (!hs || !pdp || !pio) {
        DebugJxlTrace("JxlPlugin::PageDecode: hs, pdp, or pio is NULL -> IDE_InvalidParam");
        return IDE_InvalidParam;
    }

    DebugJxlTrace("JxlPlugin::PageDecode: hs=%p nPage=%d nWidth=%d nHeight=%d dwFlags=0x%lX quality=%d",
                  hs, pdp->nPage, pdp->nWidth, pdp->nHeight, pdp->dwFlags, pdp->quality);

    JxlDecoder* decoder = static_cast<JxlDecoder*>(hs);
    if (pdp->nPage < 0 || pdp->nPage >= 1) {
        DebugJxlTrace("JxlPlugin::PageDecode: nPage=%d out of range -> IDE_NoPage", pdp->nPage);
        return IDE_NoPage;
    }

    // Resolve output dimensions FIRST - this tells us whether ACDSee wants a
    // small thumbnail or a full-size view, so we can pick a sensible thread
    // count instead of hammering the CPU in both cases.
    const auto [dstW, dstH] = decoder->resolveOutputSize(pdp->nWidth, pdp->nHeight);
    const bool fullSize = (dstW == decoder->getWidth() && dstH == decoder->getHeight());
    const int  threads  = fullSize ? 8 : 4;

    if (!decoder->decodePixels(threads)) {
        DebugJxlTrace("JxlPlugin::PageDecode: decodePixels(%d) FAILED -> IDE_UnknownFormat",
                      threads);
        return IDE_UnknownFormat;
    }

    // Allocate DIB
    const int    dstStride  = ((dstW * 3 + 3) / 4) * 4;      // 4-byte aligned
    const size_t imageSize  = (size_t)dstStride * dstH;
    const size_t dibSize    = sizeof(BITMAPINFOHEADER) + imageSize;

    HGLOBAL hDIB = GlobalAlloc(GMEM_FIXED | GMEM_ZEROINIT, dibSize);
    if (!hDIB) {
        DWORD err = GetLastError();
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        DebugJxlTrace("JxlPlugin::PageDecode: GlobalAlloc FAILED"
                      " size=%dx%d dibSize=%zu KB"
                      " availVirt=%zu MB availPhys=%zu MB LastError=%lu -> IDE_TooBig",
                      dstW, dstH, dibSize / 1024,
                      (size_t)ms.ullAvailVirtual / (1024 * 1024),
                      (size_t)ms.ullAvailPhys / (1024 * 1024),
                      err);
        return IDE_TooBig;
    }

    // Fill BITMAPINFOHEADER (24-bit bottom-up BI_RGB)
    BITMAPINFOHEADER* pBih = static_cast<BITMAPINFOHEADER*>(hDIB);
    pBih->biSize        = sizeof(BITMAPINFOHEADER);
    pBih->biWidth       = dstW;
    pBih->biHeight      = dstH;   // positive = bottom-up
    pBih->biPlanes      = 1;
    pBih->biBitCount    = 24;
    pBih->biCompression = BI_RGB;
    pBih->biSizeImage   = (DWORD)imageSize;

    // Decode pixel data into buffer after the BITMAPINFOHEADER
    uint8_t* pDst = static_cast<uint8_t*>(hDIB) + sizeof(BITMAPINFOHEADER);
    if (!decoder->getFrame(pdp->nPage, pDst, dstStride, dstW, dstH)) {
        GlobalFree(hDIB);
        DebugJxlTrace("JxlPlugin::PageDecode: getFrame FAILED -> IDE_CorruptData");
        return IDE_CorruptData;
    }

    // Populate output struct
    pio->dwFlags = 0;
    pio->hdib    = hDIB;
    pio->hemf    = NULL;
    pio->rc.left   = 0;
    pio->rc.top    = 0;
    pio->rc.right  = dstW;
    pio->rc.bottom = dstH;
    pio->pParamEx  = NULL;

    return IDE_OK;
}

// ===========================================================================
// CloseImage - destroy the decoder created by OpenImage
// ===========================================================================

int JxlPlugin::CloseImage(ID_StateHdl hs)
{
    DebugJxlTrace("JxlPlugin::CloseImage: hs=%p", hs);
    delete static_cast<JxlDecoder*>(hs);
    return IDE_OK;
}

// ===========================================================================
// ShowPlugInDialog - "About" dialog
// ===========================================================================

void JxlPlugin::ShowPlugInDialog(HWND hWndParent)
{
    DialogBox(JxlPlugin::g_hModule, MAKEINTRESOURCE(IDD_ABOUT),
              hWndParent, AboutDlgProc);
}

// ===========================================================================
// AboutDlgProc - About dialog window procedure
// ===========================================================================

INT_PTR CALLBACK JxlPlugin::AboutDlgProc(HWND hDlg, UINT message,
                                         WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_INITDIALOG: {
        char version[64] = {0};
        LoadString(JxlPlugin::g_hModule, IDS_VERSION, version, sizeof(version));
        SetDlgItemText(hDlg, IDC_VERSION, version);
        return (INT_PTR)TRUE;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            EndDialog(hDlg, LOWORD(wParam));
            return (INT_PTR)TRUE;
        }
        break;
    }

    return (INT_PTR)FALSE;
}
