/*
* 文件资源管理器背景工具扩展 (Win10 中+右两栏无缝大图 & 纯 GDI 预缩放缓存稳定版)
* 
* Author: Maple (Modified for Middle+Right Seamless Background, Hot-Reload & Safe GDI Cache)
* date: 2021-7-13 Create
* Copyright winmoes.com
*/
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <random>
#include <iostream>
#include <mutex>
#include <memory>

//GDI 相关 Using GDI
#include <comdef.h>
#include <gdiplus.h>
#pragma comment(lib, "GdiPlus.lib")

#include "MinHook.h"
#include "ShellLoader.h"
#include "WinAPI.h"
#include "HookDef.h"

//AlphaBlend & UxTheme
#pragma comment(lib, "Msimg32.lib")
#pragma comment(lib, "UxTheme.lib")

using namespace Gdiplus;

// 保护被 Hook 的 Win32 API 的 GetLastError() 不被扩展逻辑污染
struct LastErrorGuard
{
    DWORD err;
    LastErrorGuard() : err(GetLastError()) {}
    ~LastErrorGuard() { SetLastError(err); }
};

//全局变量
#pragma region GlobalVariable

HMODULE g_hModule = NULL;           //全局模块句柄 Global module handle
bool m_isInitHook = false;          //Hook初始化标志 Hook init flag

ULONG_PTR m_gdiplusToken = 0;       //GDI初始化标志 GDI Init flag

// 纯 Win32 GDI 预缩放缓存 (不使用 Gdiplus::Graphics，彻底避免绘制期崩溃)
struct ScaledCache
{
    std::shared_ptr<BitmapGDI> srcRef;
    int posMode = -1;
    SIZE canvasSize{ 0, 0 };
    SIZE dstSize{ 0, 0 };
    POINT rootPos{ 0, 0 };
    HDC pMem = nullptr;
    HBITMAP pBmp = nullptr;
    HGDIOBJ oldObj = nullptr;

    ~ScaledCache()
    {
        if (pMem)
        {
            if (oldObj) SelectObject(pMem, oldObj);
            if (_DeleteDC_) _DeleteDC_(pMem);
            else DeleteDC(pMem);
        }
        if (pBmp) DeleteObject(pBmp);
    }
};

struct TrackedWndInfo
{
    HWND hRootWnd = nullptr;        //中+右共同的容器窗口 (DUIViewWndClassName / ShellTabWindowClass)
    SIZE lastRootSize{ 0, 0 };
    POINT lastOffset{ 0, 0 };
    LONG lastCanvasX = -1;
    bool hasLastBounds = false;
};

struct ThreadWindowGroup
{
    int imgIndex = 0;               //整个窗口(中+右两栏)共用同一张图片索引
    bool hasImgIndex = false;
    bool initialDocDone = false;    //首次打开页面不重复闪切，之后切文件夹再随机换图
    HWND hShellView = nullptr;      //中间文件区外壳 (SHELLDLL_DefView)，用来确定中栏左边界
    std::shared_ptr<ScaledCache> scaledCache;
    std::unordered_map<HWND, TrackedWndInfo> wnds;
};

std::mutex m_duiMutex;
std::unordered_map<DWORD, ThreadWindowGroup> m_threadGroups;
std::unordered_map<HWND, DWORD> m_hwndToThread;
std::unordered_map<HDC, HWND> m_hdcToHwnd;
std::unordered_map<HPAINTBUFFER, HDC> m_paintBufToHdc;

std::mutex m_srcDcMutex;            //串行化读取源位图 HDC，避免多窗口并发 GDI 竞态

struct imgInfo
{
    std::wstring fileName;
    size_t fileSize = 0;
    std::shared_ptr<BitmapGDI> bmp;
};

struct Config
{
    /* 0 = Left top
    *  1 = Right top
    *  2 = Left bottom
    *  3 = Right bottom
    *  4 = Center
    *  5 = Zoom
    *  6 = Zoom Fill
    */
    int imgPosMode = 6;                 //图片定位方式 Image position mode type
    bool isRandom = true;               //随机显示图片 Random pictures
    bool isCustom = false;              //自定义文件夹图片
    bool noerror = false;               //不显示错误
    BYTE imgAlpha = 165;                //图片透明度 Image alpha
    std::wstring folder;                //自定义图片路径
    std::vector<imgInfo> imageList;     //背景图列表 background image list
} m_config;                             //配置信息 config

std::mutex m_cfgMutex;                  //保护 m_config 读写，避免绘制线程与重载线程冲突
std::mutex m_cfgLoadMutex;              //串行化 LoadSettings
bool m_hasLoadedCfgOnce = false;
FILETIME m_lastCfgWriteTime{};
FILETIME m_lastImgDirWriteTime{};
bool m_hasCfgWriteTime = false;
bool m_hasImgDirWriteTime = false;
bool m_lastLoadRandom = true;
bool m_lastLoadCustom = false;
std::wstring m_lastLoadFolder;

//mt随机数
std::random_device rd;
std::mt19937 gen(rd());
std::uniform_int_distribution<> dis(0, INT_MAX);

#define M_RAND dis(gen)

#pragma endregion

extern void LoadSettings(bool loadimg); //加载dll设置

static bool GetPathWriteTime(const std::wstring& path, FILETIME& outTime)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return false;
    outTime = data.ftLastWriteTime;
    return true;
}

static bool FileTimeEqual(const FILETIME& a, const FILETIME& b)
{
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

static void CalcScaledLayout(SIZE srcSize, SIZE canvasSize, int posMode, POINT& outRootPos, SIZE& outDstSize)
{
    outRootPos = { 0, 0 };
    outDstSize = canvasSize;

    if (posMode == 6)
    {
        static auto calcAspectRatio = [](int fromWidth, int fromHeight, int toWidthOrHeight, bool isWidth)
        {
            if (isWidth)
                return (int)std::round(((float)fromHeight * ((float)toWidthOrHeight / (float)fromWidth)));
            return (int)std::round(((float)fromWidth * ((float)toWidthOrHeight / (float)fromHeight)));
        };

        int newWidth = calcAspectRatio(srcSize.cx, srcSize.cy, canvasSize.cy, false);
        int newHeight = canvasSize.cy;
        outRootPos.x = newWidth - canvasSize.cx;
        outRootPos.x /= 2;
        if (outRootPos.x != 0) outRootPos.x = -outRootPos.x;
        outRootPos.y = 0;

        if (newWidth < canvasSize.cx)
        {
            newWidth = canvasSize.cx;
            newHeight = calcAspectRatio(srcSize.cx, srcSize.cy, canvasSize.cx, true);
            outRootPos.x = 0;
            outRootPos.y = newHeight - canvasSize.cy;
            outRootPos.y /= 2;
            if (outRootPos.y != 0) outRootPos.y = -outRootPos.y;
        }
        outDstSize = { newWidth, newHeight };
    }
}

static std::shared_ptr<ScaledCache> GetOrBuildScaledCache(
    DWORD tid,
    const std::shared_ptr<BitmapGDI>& pBgBmp,
    int posMode,
    SIZE canvasSize,
    POINT rootPos,
    SIZE dstSize)
{
    if (!pBgBmp || !pBgBmp->pBmp || !pBgBmp->pMem)
        return nullptr;
    if (dstSize.cx <= 0 || dstSize.cy <= 0 || dstSize.cx > 8192 || dstSize.cy > 8192)
        return nullptr;

    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto grpIt = m_threadGroups.find(tid);
        if (grpIt != m_threadGroups.end() && grpIt->second.scaledCache)
        {
            const auto& c = grpIt->second.scaledCache;
            if (c->srcRef.get() == pBgBmp.get() &&
                c->posMode == posMode &&
                c->canvasSize.cx == canvasSize.cx &&
                c->canvasSize.cy == canvasSize.cy &&
                c->dstSize.cx == dstSize.cx &&
                c->dstSize.cy == dstSize.cy &&
                c->pMem && c->pBmp)
            {
                return c;
            }
        }
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstSize.cx;
    bmi.bmiHeader.biHeight = -dstSize.cy; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits)
    {
        if (hBmp) DeleteObject(hBmp);
        return nullptr;
    }

    memset(bits, 0, (size_t)dstSize.cx * (size_t)dstSize.cy * 4);

    HDC pMem = _CreateCompatibleDC_ ? _CreateCompatibleDC_(nullptr) : CreateCompatibleDC(nullptr);
    if (!pMem)
    {
        DeleteObject(hBmp);
        return nullptr;
    }
    HGDIOBJ oldObj = SelectObject(pMem, hBmp);

    // 严格从 (0,0) 缩放到 (dstSize.cx, dstSize.cy)，全程纯 Win32 AlphaBlend，零负坐标、零 Gdiplus 风险
    BOOL ok = FALSE;
    {
        std::lock_guard<std::mutex> srcLock(m_srcDcMutex);
        BLENDFUNCTION bfFull = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        ok = AlphaBlend(pMem, 0, 0, dstSize.cx, dstSize.cy,
                        pBgBmp->pMem, 0, 0, pBgBmp->Size.cx, pBgBmp->Size.cy, bfFull);
    }

    if (!ok)
    {
        SelectObject(pMem, oldObj);
        if (_DeleteDC_) _DeleteDC_(pMem);
        else DeleteDC(pMem);
        DeleteObject(hBmp);
        return nullptr;
    }

    auto newCache = std::make_shared<ScaledCache>();
    newCache->srcRef = pBgBmp;
    newCache->posMode = posMode;
    newCache->canvasSize = canvasSize;
    newCache->dstSize = dstSize;
    newCache->rootPos = rootPos;
    newCache->pMem = pMem;
    newCache->pBmp = hBmp;
    newCache->oldObj = oldObj;

    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto grpIt = m_threadGroups.find(tid);
        if (grpIt != m_threadGroups.end())
            grpIt->second.scaledCache = newCache;
    }

    return newCache;
}

bool ShouldLoad()
{
    wchar_t pName[MAX_PATH] = {};
    GetModuleFileNameW(NULL, pName, MAX_PATH);
    //进程名转小写
    std::wstring path = std::wstring(pName);
    if (path.length() > 12)
    {
        std::wstring name = path.substr(path.length() - 12, 12);
        std::transform(name.begin(), name.end(), name.begin(), ::tolower);
        if (name == L"explorer.exe")
            return true;
    }
    if (GetIniString(GetCurDllDir() + L"\\config.ini", L"load", L"folderExt") == L"true")
    {
        if (GetModuleHandleW(L"SettingSyncHost.exe")
            || GetModuleHandleW(L"SkyDrive.exe")
            || GetModuleHandleW(L"FileManager.exe")
            || GetModuleHandleW(L"vmtoolsd.exe")
            || GetModuleHandleW(L"svchost.exe")
            || GetModuleHandleW(L"SearchIndexer.exe")
            || GetModuleHandleW(L"WSHost.exe")
            || GetModuleHandleW(L"wmpnetwk.exe")
            || GetModuleHandleW(L"dllhost.exe")
            || GetModuleHandleW(L"spoolsv.exe")
            || GetModuleHandleW(L"PhoneExperienceHost.exe")
            || GetModuleHandleW(L"RadeonSoftware.exe")
            || GetModuleHandleW(L"usysdiag.exe")
            )
        {
            return false;
        }
        return true;
    }

    return GetModuleHandleW(L"regsvr32.exe") != NULL;
}

BOOL APIENTRY DllMain(HMODULE hModule,
                      DWORD  ul_reason_for_call,
                      LPVOID lpReserved)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH && !g_hModule) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        return ShouldLoad();
    }
    if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        {
            std::lock_guard<std::mutex> lock(m_duiMutex);
            m_paintBufToHdc.clear();
            m_hdcToHwnd.clear();
            m_hwndToThread.clear();
            m_threadGroups.clear();
        }
        {
            std::lock_guard<std::mutex> lock(m_cfgMutex);
            m_config.imageList.clear();
        }
    }
    return TRUE;
}

void LoadSettings(bool loadimg)
{
    std::lock_guard<std::mutex> serialLock(m_cfgLoadMutex);

    std::wstring dllDir = GetCurDllDir();
    std::wstring cfgPath = dllDir + L"\\config.ini";

    FILETIME cfgTime{};
    bool hasCfgTime = GetPathWriteTime(cfgPath, cfgTime);
    bool cfgChanged = !m_hasLoadedCfgOnce || (hasCfgTime != m_hasCfgWriteTime) || (hasCfgTime && !FileTimeEqual(cfgTime, m_lastCfgWriteTime));

    bool isRandom = m_lastLoadRandom;
    bool isCustom = m_lastLoadCustom;
    bool noerror = false;
    std::wstring folder = m_lastLoadFolder;

    if (cfgChanged)
    {
        isRandom = (GetIniString(cfgPath, L"image", L"random") == L"true");
        isCustom = (GetIniString(cfgPath, L"image", L"custom") == L"true");
        noerror = (GetIniString(cfgPath, L"load", L"noerror") == L"true");
        folder = GetIniString(cfgPath, L"image", L"folder");

        //图片定位方式
        int imgPosMode = 6;
        std::wstring str = GetIniString(cfgPath, L"image", L"posType");
        if (!str.empty())
        {
            try { imgPosMode = std::stoi(str); }
            catch (...) { imgPosMode = 6; }
            if (imgPosMode < 0 || imgPosMode > 6)
                imgPosMode = 6;
        }

        //图片透明度
        BYTE imgAlpha = 165;
        str = GetIniString(cfgPath, L"image", L"imgAlpha");
        if (!str.empty())
        {
            int alpha = 165;
            try { alpha = std::stoi(str); }
            catch (...) { alpha = 165; }
            if (alpha > 255) alpha = 255;
            if (alpha < 0) alpha = 0;
            imgAlpha = (BYTE)alpha;
        }

        {
            std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
            m_config.isRandom = isRandom;
            m_config.isCustom = isCustom;
            m_config.noerror = noerror;
            m_config.folder = folder;
            m_config.imgPosMode = imgPosMode;
            m_config.imgAlpha = imgAlpha;
        }

        m_lastCfgWriteTime = cfgTime;
        m_hasCfgWriteTime = hasCfgTime;
    }
    else
    {
        std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
        isRandom = m_config.isRandom;
        isCustom = m_config.isCustom;
        noerror = m_config.noerror;
        folder = m_config.folder;
    }

    if (loadimg)
    {
        std::wstring imgPath = folder.empty() ? (dllDir + L"\\Image") : folder;
        FILETIME dirTime{};
        bool hasDirTime = GetPathWriteTime(imgPath, dirTime);
        bool dirChanged = !m_hasLoadedCfgOnce ||
                          (hasDirTime != m_hasImgDirWriteTime) ||
                          (hasDirTime && !FileTimeEqual(dirTime, m_lastImgDirWriteTime)) ||
                          (m_lastLoadRandom != isRandom) ||
                          (m_lastLoadCustom != isCustom) ||
                          (m_lastLoadFolder != folder);

        if (!dirChanged)
        {
            m_hasLoadedCfgOnce = true;
            return;
        }

        bool updateDirTime = true;
        if (hasDirTime)
        {
            std::vector<std::wstring> fileList;
            EnumFiles(imgPath, L"*.png", fileList);
            EnumFiles(imgPath, L"*.jpg", fileList);

            if (fileList.empty())
            {
                if (!noerror && !m_hasLoadedCfgOnce)
                    MessageBoxW(0, L"文件资源管理器背景目录没有文件，因此扩展不会有任何效果.", L"缺少图片文件", MB_ICONERROR);
                std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
                m_config.imageList.clear();
            }
            else
            {
                size_t expectedCount = (!isRandom && !isCustom) ? 1 : fileList.size();
                bool needReload = false;
                {
                    std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
                    if (!m_hasLoadedCfgOnce ||
                        m_lastLoadRandom != isRandom ||
                        m_lastLoadCustom != isCustom ||
                        m_lastLoadFolder != folder ||
                        m_config.imageList.size() != expectedCount)
                    {
                        needReload = true;
                    }
                    else
                    {
                        for (size_t i = 0; i < expectedCount; i++)
                        {
                            const auto& file = fileList[i];
                            const auto& img = m_config.imageList[i];
                            if (GetFileSize(file) != img.fileSize || GetFileName(file) != img.fileName)
                            {
                                needReload = true;
                                break;
                            }
                        }
                    }
                }

                if (needReload)
                {
                    std::vector<imgInfo> newList;
                    for (const auto& i : fileList)
                    {
                        auto bmp = std::make_shared<BitmapGDI>(i);
                        if (bmp->pMem && bmp->pBmp && bmp->Size.cx > 0 && bmp->Size.cy > 0)
                        {
                            newList.push_back({ GetFileName(i), GetFileSize(i), bmp });
                        }
                        if (!isRandom && !isCustom) break;
                    }

                    // 若有图片刚拖进来还没写完导致暂时加载不全，下次切目录会重试
                    if (newList.size() < expectedCount)
                        updateDirTime = false;

                    std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
                    m_config.imageList.swap(newList);
                }
            }
        }
        else if (!noerror && !m_hasLoadedCfgOnce)
        {
            MessageBoxW(0, L"文件资源管理器背景目录不存在，因此扩展不会有任何效果.", L"缺少图片目录", MB_ICONERROR);
        }

        if (updateDirTime)
        {
            m_lastImgDirWriteTime = dirTime;
            m_hasImgDirWriteTime = hasDirTime;
        }
        m_lastLoadRandom = isRandom;
        m_lastLoadCustom = isCustom;
        m_lastLoadFolder = folder;
    }

    m_hasLoadedCfgOnce = true;
}

/*
* 判断新创建的窗口是否属于资源管理器的【中+右】两栏区域
* 严格排除左侧导航栏 (SysTreeView32 / NamespaceTreeControl) 及顶部标题栏/Ribbon/地址栏/搜索栏
*/
static bool IdentifyExplorerPane(HWND hWnd, HWND hWndParent, const std::wstring& className, HWND& outRootWnd, HWND& outShellView)
{
    outRootWnd = nullptr;
    outShellView = nullptr;

    if (!hWnd || !hWndParent)
        return false;

    if (className != L"DirectUIHWND" &&
        className != L"Shell Preview Extension Host" &&
        className != L"Static")
    {
        return false;
    }

    std::wstring parentCls = GetWindowClassName(hWndParent);

    HWND hDUIView = nullptr;
    HWND hTabOrDlg = nullptr;
    HWND hShellView = nullptr;
    bool underPreviewHost = false;
    bool underNamespaceTree = false;
    bool isDirectChildOfDUIView = (parentCls == L"DUIViewWndClassName");

    HWND cur = hWndParent;
    for (int depth = 0; depth < 8 && cur; ++depth)
    {
        std::wstring cls = GetWindowClassName(cur);
        if (cls == L"SHELLDLL_DefView")
        {
            if (!hShellView)
                hShellView = cur;
        }
        else if (cls == L"NamespaceTreeControl")
        {
            underNamespaceTree = true;
        }
        else if (cls == L"Shell Preview Extension Host")
        {
            underPreviewHost = true;
        }
        else if (cls == L"DUIViewWndClassName")
        {
            if (!hDUIView)
                hDUIView = cur;
        }
        else if (cls == L"ShellTabWindowClass" || cls == L"#32770")
        {
            hTabOrDlg = cur;
            break;
        }
        cur = GetAncestor(cur, GA_PARENT);
    }

    if (!hTabOrDlg || underNamespaceTree)
        return false;

    bool matched = false;
    if (className == L"DirectUIHWND")
    {
        if (parentCls == L"SHELLDLL_DefView" || isDirectChildOfDUIView || underPreviewHost)
            matched = true;
    }
    else if (className == L"Shell Preview Extension Host")
    {
        matched = true;
    }
    else if (className == L"Static")
    {
        if (underPreviewHost)
            matched = true;
    }

    if (!matched)
        return false;

    outRootWnd = hDUIView ? hDUIView : hTabOrDlg;
    outShellView = hShellView;
    return true;
}

static void DrawPaneBackground(HDC hDC, const RECT* lprc)
{
    // 随时按住物理 ESC 键可立即暂停绘制
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000)
        return;

    if (!hDC || !lprc)
        return;
    if (lprc->right <= lprc->left || lprc->bottom <= lprc->top)
        return;

    HWND hWnd = nullptr;
    HWND hRootWnd = nullptr;
    HWND hShellView = nullptr;
    DWORD tid = 0;
    int imgIndex = 0;
    SIZE lastRootSize{ 0, 0 };
    POINT lastOffset{ 0, 0 };
    LONG lastCanvasX = -1;
    bool hasLastBounds = false;

    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto dcIt = m_hdcToHwnd.find(hDC);
        if (dcIt != m_hdcToHwnd.end())
        {
            hWnd = dcIt->second;
        }
        else
        {
            HWND wndFromDc = WindowFromDC(hDC);
            if (wndFromDc && m_hwndToThread.find(wndFromDc) != m_hwndToThread.end())
                hWnd = wndFromDc;
        }

        if (!hWnd)
            return;

        auto thrIt = m_hwndToThread.find(hWnd);
        if (thrIt == m_hwndToThread.end())
            return;

        tid = thrIt->second;
        auto grpIt = m_threadGroups.find(tid);
        if (grpIt == m_threadGroups.end())
            return;

        auto wndIt = grpIt->second.wnds.find(hWnd);
        if (wndIt == grpIt->second.wnds.end())
            return;

        imgIndex = grpIt->second.imgIndex;
        hShellView = grpIt->second.hShellView;
        hRootWnd = wndIt->second.hRootWnd;
        lastRootSize = wndIt->second.lastRootSize;
        lastOffset = wndIt->second.lastOffset;
        lastCanvasX = wndIt->second.lastCanvasX;
        hasLastBounds = wndIt->second.hasLastBounds;
    }

    std::shared_ptr<BitmapGDI> pBgBmp;
    int imgPosMode = 6;
    BYTE imgAlpha = 165;
    {
        std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
        if (m_config.imageList.empty())
            return;
        if (imgIndex < 0 || (size_t)imgIndex >= m_config.imageList.size())
            imgIndex = 0;
        pBgBmp = m_config.imageList[imgIndex].bmp;
        imgPosMode = m_config.imgPosMode;
        imgAlpha = m_config.imgAlpha;
    }

    if (!pBgBmp || !pBgBmp->pMem || !pBgBmp->pBmp || pBgBmp->Size.cx <= 0 || pBgBmp->Size.cy <= 0)
        return;

    if (!hRootWnd || !IsWindow(hRootWnd))
        hRootWnd = hWnd;

    RECT rootRc{};
    if (!GetClientRect(hRootWnd, &rootRc))
        return;

    SIZE rootSize = { rootRc.right - rootRc.left, rootRc.bottom - rootRc.top };
    if (rootSize.cx <= 0 || rootSize.cy <= 0)
        return;

    // 确定【中+右】两栏的联合左边界 (从中间文件区左边缘开始，避开左侧导航栏)
    LONG canvasX = 0;
    if (hShellView && IsWindow(hShellView) && IsWindowVisible(hShellView))
    {
        POINT shellTopLeft = { 0, 0 };
        MapWindowPoints(hShellView, hRootWnd, &shellTopLeft, 1);
        if (shellTopLeft.x > 0 && shellTopLeft.x < rootSize.cx)
            canvasX = shellTopLeft.x;
    }

    SIZE canvasSize = { rootSize.cx - canvasX, rootSize.cy };
    if (canvasSize.cx <= 0 || canvasSize.cy <= 0)
        return;

    // 计算当前栏位(中/右)相对于容器窗口左上角的像素偏移
    POINT offset = { 0, 0 };
    if (hWnd != hRootWnd)
        MapWindowPoints(hWnd, hRootWnd, &offset, 1);

    if (!hasLastBounds ||
        lastRootSize.cx != rootSize.cx ||
        lastRootSize.cy != rootSize.cy ||
        lastOffset.x != offset.x ||
        lastOffset.y != offset.y ||
        lastCanvasX != canvasX)
    {
        bool needInvalidate = hasLastBounds && (imgPosMode != 0);
        {
            std::lock_guard<std::mutex> lock(m_duiMutex);
            auto thrIt = m_hwndToThread.find(hWnd);
            if (thrIt != m_hwndToThread.end())
            {
                auto grpIt = m_threadGroups.find(thrIt->second);
                if (grpIt != m_threadGroups.end())
                {
                    auto wndIt = grpIt->second.wnds.find(hWnd);
                    if (wndIt != grpIt->second.wnds.end())
                    {
                        wndIt->second.lastRootSize = rootSize;
                        wndIt->second.lastOffset = offset;
                        wndIt->second.lastCanvasX = canvasX;
                        wndIt->second.hasLastBounds = true;
                    }
                }
            }
        }
        if (needInvalidate)
            InvalidateRect(hWnd, NULL, TRUE);
    }

    // 只落在左侧导航栏下方的区域不绘制图片，保持左侧完全干净
    LONG minLocalX = canvasX - offset.x;
    LONG clipLeft = (lprc->left > minLocalX) ? lprc->left : minLocalX;
    if (clipLeft >= lprc->right)
        return;

    BLENDFUNCTION bf = { AC_SRC_OVER, 0, imgAlpha, AC_SRC_ALPHA };

    if (imgPosMode == 5 || imgPosMode == 6)
    {
        POINT rootPos = { 0, 0 };
        SIZE dstSize = canvasSize;
        CalcScaledLayout(pBgBmp->Size, canvasSize, imgPosMode, rootPos, dstSize);

        std::shared_ptr<ScaledCache> cached = GetOrBuildScaledCache(tid, pBgBmp, imgPosMode, canvasSize, rootPos, dstSize);
        if (cached && cached->pMem)
        {
            LONG imgLeft = canvasX + cached->rootPos.x - offset.x;
            LONG imgTop = cached->rootPos.y - offset.y;
            LONG imgW = cached->dstSize.cx;
            LONG imgH = cached->dstSize.cy;

            LONG drawLeft = (clipLeft > imgLeft) ? clipLeft : imgLeft;
            LONG drawTop = (lprc->top > imgTop) ? lprc->top : imgTop;
            LONG imgRight = imgLeft + imgW;
            LONG imgBottom = imgTop + imgH;
            LONG drawRight = (lprc->right < imgRight) ? lprc->right : imgRight;
            LONG drawBottom = (lprc->bottom < imgBottom) ? lprc->bottom : imgBottom;

            if (drawLeft >= drawRight || drawTop >= drawBottom)
                return;

            LONG drawW = drawRight - drawLeft;
            LONG drawH = drawBottom - drawTop;
            LONG srcX = drawLeft - imgLeft;
            LONG srcY = drawTop - imgTop;

            AlphaBlend(hDC, drawLeft, drawTop, drawW, drawH, cached->pMem, srcX, srcY, drawW, drawH, bf);
            return;
        }

        // 若缓存构建失败则安全回退到直接缩放绘制
        POINT pos = { canvasX + rootPos.x - offset.x, rootPos.y - offset.y };
        SaveDC(hDC);
        IntersectClipRect(hDC, clipLeft, lprc->top, lprc->right, lprc->bottom);
        {
            std::lock_guard<std::mutex> srcLock(m_srcDcMutex);
            AlphaBlend(hDC, pos.x, pos.y, dstSize.cx, dstSize.cy, pBgBmp->pMem, 0, 0, pBgBmp->Size.cx, pBgBmp->Size.cy, bf);
        }
        RestoreDC(hDC, -1);
        return;
    }

    POINT rootPos = { 0, 0 };
    switch (imgPosMode)
    {
    case 0://左上
        rootPos = { 0, 0 };
        break;
    case 1://右上
        rootPos.x = canvasSize.cx - pBgBmp->Size.cx;
        rootPos.y = 0;
        break;
    case 2://左下
        rootPos.x = 0;
        rootPos.y = canvasSize.cy - pBgBmp->Size.cy;
        break;
    case 3://右下
        rootPos.x = canvasSize.cx - pBgBmp->Size.cx;
        rootPos.y = canvasSize.cy - pBgBmp->Size.cy;
        break;
    case 4://居中
        rootPos.x = (canvasSize.cx - pBgBmp->Size.cx) >> 1;
        rootPos.y = (canvasSize.cy - pBgBmp->Size.cy) >> 1;
        break;
    default:
        rootPos.x = canvasSize.cx - pBgBmp->Size.cx;
        rootPos.y = canvasSize.cy - pBgBmp->Size.cy;
        break;
    }

    LONG imgLeft = canvasX + rootPos.x - offset.x;
    LONG imgTop = rootPos.y - offset.y;
    LONG imgW = pBgBmp->Size.cx;
    LONG imgH = pBgBmp->Size.cy;

    LONG drawLeft = (clipLeft > imgLeft) ? clipLeft : imgLeft;
    LONG drawTop = (lprc->top > imgTop) ? lprc->top : imgTop;
    LONG imgRight = imgLeft + imgW;
    LONG imgBottom = imgTop + imgH;
    LONG drawRight = (lprc->right < imgRight) ? lprc->right : imgRight;
    LONG drawBottom = (lprc->bottom < imgBottom) ? lprc->bottom : imgBottom;

    if (drawLeft >= drawRight || drawTop >= drawBottom)
        return;

    LONG drawW = drawRight - drawLeft;
    LONG drawH = drawBottom - drawTop;
    LONG srcX = drawLeft - imgLeft;
    LONG srcY = drawTop - imgTop;

    std::lock_guard<std::mutex> srcLock(m_srcDcMutex);
    AlphaBlend(hDC, drawLeft, drawTop, drawW, drawH, pBgBmp->pMem, srcX, srcY, drawW, drawH, bf);
}

/*
* ShellLoader
* 文件资源管理器创建窗口时会调用 我们可以在这里更新一下配置
*/
void OnWindowLoad()
{
    //如果按住物理 ESC 键则跳过初始化
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000)
        return;

    if (!m_isInitHook)
    {
        CoInitialize(nullptr);
        GdiplusStartupInput StartupInput;
        GdiplusStartup(&m_gdiplusToken, &StartupInput, NULL);

#ifdef _DEBUG
        AllocConsole();
        FILE* pOut = NULL;
        freopen_s(&pOut, "conout$", "w", stdout);
        freopen_s(&pOut, "conout$", "w", stderr);
        std::wcout.imbue(std::locale("chs"));
#endif
        if (MH_Initialize() == MH_OK)
        {
            CreateMHook(CreateWindowExW, MyCreateWindowExW, _CreateWindowExW_, 1);
            CreateMHook(DestroyWindow, MyDestroyWindow, _DestroyWindow_, 2);
            CreateMHook(BeginPaint, MyBeginPaint, _BeginPaint_, 3);
            CreateMHook(EndPaint, MyEndPaint, _EndPaint_, 4);
            CreateMHook(FillRect, MyFillRect, _FillRect_, 5);
            CreateMHook(CreateCompatibleDC, MyCreateCompatibleDC, _CreateCompatibleDC_, 6);
            CreateMHook(DeleteDC, MyDeleteDC, _DeleteDC_, 7);
            CreateMHook(BeginBufferedPaint, MyBeginBufferedPaint, _BeginBufferedPaint_, 8);
            CreateMHook(EndBufferedPaint, MyEndBufferedPaint, _EndBufferedPaint_, 9);
            CreateMHook(ExtTextOutW, MyExtTextOutW, _ExtTextOutW_, 10);
            CreateMHook(ScrollWindowEx, MyScrollWindowEx, _ScrollWindowEx_, 11);
            MH_EnableHook(MH_ALL_HOOKS);
        }
        else if (GetIniString(GetCurDllDir() + L"\\config.ini", L"load", L"noerror") == L"false")
        {
            MessageBoxW(0, L"Failed to initialize disassembly!\nSuspected duplicate load extension", L"MTweaker Error", MB_ICONERROR | MB_OK);
            FreeLibraryAndExitThread(g_hModule, 0);
        }
        m_isInitHook = true;
    }
    LoadSettings(true);
}

/*
* ShellLoader
* 文件资源管理器页面加载完毕后会调用
*/
void OnDocComplete(std::wstring path, DWORD threadID)
{
    LoadSettings(true);

    bool isCustom = false;
    bool isRandom = true;
    size_t imgCount = 0;
    {
        std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
        isCustom = m_config.isCustom;
        isRandom = m_config.isRandom;
        imgCount = m_config.imageList.size();
    }

    if (imgCount == 0)
        return;

    int customIndex = -1;
    if (isCustom)
    {
        std::wstring fileName = GetIniString(GetCurDllDir() + L"\\config.ini", std::move(path), L"img");
        if (!fileName.empty())
        {
            std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
            for (size_t i = 0; i < m_config.imageList.size(); i++)
            {
                if (m_config.imageList[i].fileName == fileName)
                {
                    customIndex = (int)i;
                    break;
                }
            }
        }
    }

    std::vector<HWND> wndsToRefresh;
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto grpIt = m_threadGroups.find(threadID);
        if (grpIt == m_threadGroups.end())
            return;

        auto& group = grpIt->second;
        bool changed = false;

        if (customIndex >= 0)
        {
            if (group.imgIndex != customIndex || !group.hasImgIndex)
            {
                group.imgIndex = customIndex;
                group.hasImgIndex = true;
                changed = true;
            }
            group.initialDocDone = true;
        }
        else if (isRandom && imgCount > 1)
        {
            if (!group.initialDocDone && group.hasImgIndex)
            {
                group.initialDocDone = true;
            }
            else
            {
                int nextIdx = 0;
                do {
                    nextIdx = (int)(M_RAND % imgCount);
                } while (group.hasImgIndex && nextIdx == group.imgIndex);
                group.imgIndex = nextIdx;
                group.hasImgIndex = true;
                group.initialDocDone = true;
                changed = true;
            }
        }
        else
        {
            if (!group.hasImgIndex || group.imgIndex != 0)
            {
                group.imgIndex = 0;
                group.hasImgIndex = true;
                changed = true;
            }
            group.initialDocDone = true;
        }

        if (changed)
        {
            for (const auto& kv : group.wnds)
                wndsToRefresh.push_back(kv.first);
        }
    }

    for (HWND hWnd : wndsToRefresh)
        InvalidateRect(hWnd, NULL, TRUE);
}

HWND MyCreateWindowExW(
    DWORD     dwExStyle,
    LPCWSTR   lpClassName,
    LPCWSTR   lpWindowName,
    DWORD     dwStyle,
    int       X,
    int       Y,
    int       nWidth,
    int       nHeight,
    HWND      hWndParent,
    HMENU     hMenu,
    HINSTANCE hInstance,
    LPVOID    lpParam
)
{
    HWND hWnd = _CreateWindowExW_(dwExStyle, lpClassName, lpWindowName, dwStyle,
        X, Y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
    LastErrorGuard guard;

    if (hWnd && hWndParent)
    {
        std::wstring className = GetWindowClassName(hWnd);
        HWND hRootWnd = nullptr;
        HWND hShellView = nullptr;

        if (IdentifyExplorerPane(hWnd, hWndParent, className, hRootWnd, hShellView))
        {
            bool isRandom = true;
            size_t imgSize = 0;
            {
                std::lock_guard<std::mutex> cfgLock(m_cfgMutex);
                isRandom = m_config.isRandom;
                imgSize = m_config.imageList.size();
            }

            DWORD tid = GetCurrentThreadId();
            std::lock_guard<std::mutex> lock(m_duiMutex);
            auto& group = m_threadGroups[tid];
            if (hShellView)
                group.hShellView = hShellView;

            if (!group.hasImgIndex)
            {
                if (isRandom && imgSize > 0)
                    group.imgIndex = (int)(M_RAND % imgSize);
                else
                    group.imgIndex = 0;
                group.hasImgIndex = true;
            }

            TrackedWndInfo info;
            info.hRootWnd = hRootWnd;
            group.wnds[hWnd] = info;
            m_hwndToThread[hWnd] = tid;
        }
    }
    return hWnd;
}

BOOL MyDestroyWindow(HWND hWnd)
{
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto thrIt = m_hwndToThread.find(hWnd);
        if (thrIt != m_hwndToThread.end())
        {
            DWORD tid = thrIt->second;

            for (auto dcIt = m_hdcToHwnd.begin(); dcIt != m_hdcToHwnd.end(); )
            {
                if (dcIt->second == hWnd)
                    dcIt = m_hdcToHwnd.erase(dcIt);
                else
                    ++dcIt;
            }

            auto grpIt = m_threadGroups.find(tid);
            if (grpIt != m_threadGroups.end())
            {
                grpIt->second.wnds.erase(hWnd);
                if (grpIt->second.wnds.empty())
                {
                    m_threadGroups.erase(grpIt);
                }
            }
            m_hwndToThread.erase(thrIt);
        }
    }
    return _DestroyWindow_(hWnd);
}

HDC MyBeginPaint(HWND hWnd, LPPAINTSTRUCT lpPaint)
{
    HDC hDC = _BeginPaint_(hWnd, lpPaint);
    LastErrorGuard guard;

    if (hDC && hWnd)
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        if (m_hwndToThread.find(hWnd) != m_hwndToThread.end())
            m_hdcToHwnd[hDC] = hWnd;
    }
    return hDC;
}

BOOL MyEndPaint(HWND hWnd, const PAINTSTRUCT* lpPaint)
{
    if (lpPaint && lpPaint->hdc)
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto it = m_hdcToHwnd.find(lpPaint->hdc);
        if (it != m_hdcToHwnd.end() && it->second == hWnd)
            m_hdcToHwnd.erase(it);
    }
    return _EndPaint_(hWnd, lpPaint);
}

int MyFillRect(HDC hDC, const RECT* lprc, HBRUSH hbr)
{
    int ret = _FillRect_(hDC, lprc, hbr);
    LastErrorGuard guard;

    DrawPaneBackground(hDC, lprc);
    return ret;
}

HDC MyCreateCompatibleDC(HDC hDC)
{
    HDC retDC = _CreateCompatibleDC_(hDC);
    LastErrorGuard guard;

    if (retDC && hDC)
    {
        HWND wndFromDc = WindowFromDC(hDC);
        std::lock_guard<std::mutex> lock(m_duiMutex);
        if (wndFromDc && m_hwndToThread.find(wndFromDc) != m_hwndToThread.end())
        {
            m_hdcToHwnd[retDC] = wndFromDc;
        }
        else
        {
            auto it = m_hdcToHwnd.find(hDC);
            if (it != m_hdcToHwnd.end())
                m_hdcToHwnd[retDC] = it->second;
        }
    }
    return retDC;
}

BOOL MyDeleteDC(HDC hDC)
{
    if (hDC)
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        m_hdcToHwnd.erase(hDC);
    }
    return _DeleteDC_(hDC);
}

HPAINTBUFFER WINAPI MyBeginBufferedPaint(
    HDC hdcTarget,
    const RECT* prcTarget,
    BP_BUFFERFORMAT dwFormat,
    BP_PAINTPARAMS* pPaintParams,
    HDC* phdc)
{
    HPAINTBUFFER hBuf = _BeginBufferedPaint_(hdcTarget, prcTarget, dwFormat, pPaintParams, phdc);
    LastErrorGuard guard;

    if (hBuf && phdc && *phdc && hdcTarget)
    {
        HWND wndFromDc = WindowFromDC(hdcTarget);
        std::lock_guard<std::mutex> lock(m_duiMutex);
        HWND targetHwnd = nullptr;
        if (wndFromDc && m_hwndToThread.find(wndFromDc) != m_hwndToThread.end())
        {
            targetHwnd = wndFromDc;
        }
        else
        {
            auto it = m_hdcToHwnd.find(hdcTarget);
            if (it != m_hdcToHwnd.end())
                targetHwnd = it->second;
        }

        if (targetHwnd)
        {
            m_hdcToHwnd[*phdc] = targetHwnd;
            m_paintBufToHdc[hBuf] = *phdc;
        }
    }
    return hBuf;
}

HRESULT WINAPI MyEndBufferedPaint(HPAINTBUFFER hBufferedPaint, BOOL fUpdateTarget)
{
    if (hBufferedPaint)
    {
        std::lock_guard<std::mutex> lock(m_duiMutex);
        auto it = m_paintBufToHdc.find(hBufferedPaint);
        if (it != m_paintBufToHdc.end())
        {
            m_hdcToHwnd.erase(it->second);
            m_paintBufToHdc.erase(it);
        }
    }
    return _EndBufferedPaint_(hBufferedPaint, fUpdateTarget);
}

BOOL WINAPI MyExtTextOutW(
    HDC hdc,
    int x,
    int y,
    UINT options,
    const RECT* lprect,
    LPCWSTR lpString,
    UINT c,
    const INT* lpDx)
{
    BOOL ret = _ExtTextOutW_(hdc, x, y, options, lprect, lpString, c, lpDx);
    LastErrorGuard guard;

    if (ret && c == 0 && (options & ETO_OPAQUE) && lprect != nullptr)
    {
        DrawPaneBackground(hdc, lprect);
    }
    return ret;
}

int WINAPI MyScrollWindowEx(
    HWND hWnd,
    int dx,
    int dy,
    const RECT* prcScroll,
    const RECT* prcClip,
    HRGN hrgnUpdate,
    LPRECT prcUpdate,
    UINT flags)
{
    return _ScrollWindowEx_(hWnd, dx, dy, prcScroll, prcClip, hrgnUpdate, prcUpdate, flags);
}
