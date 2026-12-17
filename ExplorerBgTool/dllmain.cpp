/*
* 文件资源管理器背景工具扩展 (Win10 左中右三栏无缝大图版)
* 
* Author: Maple (Modified for 3-Pane Seamless Background on Win10)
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

//全局变量
#pragma region GlobalVariable

HMODULE g_hModule = NULL;           //全局模块句柄 Global module handle
bool m_isInitHook = false;          //Hook初始化标志 Hook init flag
bool m_isRefreshCfg = false;

ULONG_PTR m_gdiplusToken = 0;       //GDI初始化标志 GDI Init flag

struct TrackedWndInfo
{
    HWND hRootWnd = nullptr;        //三栏共同的容器窗口 (DUIViewWndClassName / ShellTabWindowClass)
    bool isTreeView = false;        //是否为左侧导航树 (SysTreeView32)
    SIZE lastRootSize{ 0, 0 };
    POINT lastOffset{ 0, 0 };
    bool hasLastBounds = false;
};

struct ThreadWindowGroup
{
    int imgIndex = 0;               //整个窗口(三栏)共用同一张图片索引
    bool hasImgIndex = false;
    std::unordered_map<HWND, TrackedWndInfo> wnds;
};

std::mutex m_duiMutex;
std::unordered_map<DWORD, ThreadWindowGroup> m_threadGroups;
std::unordered_map<HWND, DWORD> m_hwndToThread;
std::unordered_map<HDC, HWND> m_hdcToHwnd;
std::unordered_map<HPAINTBUFFER, HDC> m_paintBufToHdc;

struct imgInfo
{
    std::wstring fileName;
    size_t fileSize = 0;
    BitmapGDI* bmp = nullptr;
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

//mt随机数
std::random_device rd;
std::mt19937 gen(rd());
std::uniform_int_distribution<> dis(0, INT_MAX);

#define M_RAND dis(gen)

#pragma endregion

extern void LoadSettings(bool loadimg); //加载dll设置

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
        for (auto& info : m_config.imageList)
        {
            delete info.bmp;
        }
        m_config.imageList.clear();
    }
    return TRUE;
}

void LoadSettings(bool loadimg)
{
    if (m_isRefreshCfg)
        return;

    m_isRefreshCfg = true;

    //加载配置 Load config
    std::wstring cfgPath = GetCurDllDir() + L"\\config.ini";
    m_config.isRandom = GetIniString(cfgPath, L"image", L"random") == L"true" ? true : false;
    m_config.isCustom = GetIniString(cfgPath, L"image", L"custom") == L"true" ? true : false;
    m_config.noerror = GetIniString(cfgPath, L"load", L"noerror") == L"true" ? true : false;
    m_config.folder = GetIniString(cfgPath, L"image", L"folder");

    //图片定位方式
    std::wstring str = GetIniString(cfgPath, L"image", L"posType");
    if (str.empty()) str = L"6";
    try { m_config.imgPosMode = std::stoi(str); }
    catch (...) { m_config.imgPosMode = 6; }
    if (m_config.imgPosMode < 0 || m_config.imgPosMode > 6)
        m_config.imgPosMode = 6;

    //图片透明度
    str = GetIniString(cfgPath, L"image", L"imgAlpha");
    if (str.empty())
        m_config.imgAlpha = 165;
    else
    {
        int alpha = 165;
        try { alpha = std::stoi(str); }
        catch (...) { alpha = 165; }
        if (alpha > 255) alpha = 255;
        if (alpha < 0) alpha = 0;
        m_config.imgAlpha = (BYTE)alpha;
    }

    //加载图像 Load Image
    if (loadimg) {
        std::wstring imgPath = m_config.folder;
        if (imgPath.empty())
            imgPath = GetCurDllDir() + L"\\Image";
        if (FileIsExist(imgPath))
        {
            std::vector<std::wstring> fileList;
            EnumFiles(imgPath, L"*.png", fileList);
            EnumFiles(imgPath, L"*.jpg", fileList);

            if (fileList.empty() && !m_config.noerror) {
                MessageBoxW(0, L"文件资源管理器背景目录没有文件，因此扩展不会有任何效果.", L"缺少图片文件", MB_ICONERROR);
                return;
            }

            //释放旧资源
            bool freeImg = false;
            if (fileList.size() != m_config.imageList.size())
            {
                if (!(m_config.imageList.size() == 1 && !m_config.isRandom))
                    freeImg = true;
            }
            else
            {
                for (size_t i = 0; i < fileList.size(); i++)
                {
                    auto& file = fileList[i];
                    auto& img = m_config.imageList[i];
                    if (GetFileSize(file) != img.fileSize || GetFileName(file) != img.fileName)
                    {
                        freeImg = true;
                        break;
                    }
                }
            }
            if (freeImg)
            {
                for (auto& info : m_config.imageList)
                {
                    delete info.bmp;
                }
                m_config.imageList.clear();

                for (auto& i : fileList)
                {
                    BitmapGDI* bmp = new BitmapGDI(i);
                    if (bmp->src)
                    {
                        m_config.imageList.push_back({ GetFileName(i), GetFileSize(i), bmp });
                    }
                    else
                        delete bmp;//图片加载失败 load failed

                    /*非随机 只加载一张
                    * Load only one image non randomly
                    */
                    if (!m_config.isRandom && !m_config.isCustom) break;
                }
            }
        }
        else if (!m_config.noerror) {
            MessageBoxW(0, L"文件资源管理器背景目录不存在，因此扩展不会有任何效果.", L"缺少图片目录", MB_ICONERROR);
        }
    }
}

/*
* 判断新创建的窗口是否属于资源管理器的左/中/右三栏区域
* 严格排除顶部的标题栏、Ribbon 功能区、地址栏、搜索栏
*/
static bool IdentifyExplorerPane(HWND hWnd, HWND hWndParent, const std::wstring& className, HWND& outRootWnd, bool& outIsTreeView)
{
    outRootWnd = nullptr;
    outIsTreeView = false;

    if (!hWnd || !hWndParent)
        return false;

    if (className != L"DirectUIHWND" &&
        className != L"SysTreeView32" &&
        className != L"NamespaceTreeControl" &&
        className != L"Shell Preview Extension Host" &&
        className != L"CtrlNotifySink" &&
        className != L"Static")
    {
        return false;
    }

    std::wstring parentCls = GetWindowClassName(hWndParent);

    HWND hDUIView = nullptr;
    HWND hTabOrDlg = nullptr;
    bool underShellView = false;
    bool underNamespaceTree = false;
    bool underPreviewHost = false;
    bool isDirectChildOfDUIView = (parentCls == L"DUIViewWndClassName");
    bool isCtrlNotifyUnderDUIView = false;

    HWND cur = hWndParent;
    for (int depth = 0; depth < 8 && cur; ++depth)
    {
        std::wstring cls = GetWindowClassName(cur);
        if (cls == L"SHELLDLL_DefView")
            underShellView = true;
        else if (cls == L"NamespaceTreeControl")
            underNamespaceTree = true;
        else if (cls == L"Shell Preview Extension Host")
            underPreviewHost = true;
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

    if (!hTabOrDlg)
        return false;

    if (className == L"CtrlNotifySink" && parentCls == L"DirectUIHWND")
    {
        HWND grandParent = GetAncestor(hWndParent, GA_PARENT);
        if (grandParent && GetWindowClassName(grandParent) == L"DUIViewWndClassName")
            isCtrlNotifyUnderDUIView = true;
    }

    bool matched = false;
    if (className == L"DirectUIHWND")
    {
        // 中间文件区、外层三栏容器(含详细信息窗格/空预览/分隔区)、预览宿主内DirectUI
        if (parentCls == L"SHELLDLL_DefView" || isDirectChildOfDUIView || underPreviewHost)
            matched = true;
    }
    else if (className == L"SysTreeView32")
    {
        // 左侧导航栏树形列表
        if (underNamespaceTree)
        {
            matched = true;
            outIsTreeView = true;
        }
    }
    else if (className == L"NamespaceTreeControl")
    {
        // 左侧导航栏外框
        matched = true;
    }
    else if (className == L"Shell Preview Extension Host")
    {
        // 右侧预览窗格宿主
        matched = true;
    }
    else if (className == L"Static")
    {
        // 仅接管预览窗格中的空白提示标签，不干涉其他无关控件
        if (underPreviewHost)
            matched = true;
    }
    else if (className == L"CtrlNotifySink")
    {
        if (isCtrlNotifyUnderDUIView)
            matched = true;
    }

    if (!matched)
        return false;

    // 优先用 DUIViewWndClassName 作为三栏对齐根窗口(不包含顶部地址栏/标题栏/文件对话框底部按钮)
    outRootWnd = hDUIView ? hDUIView : hTabOrDlg;
    return true;
}

static void DrawPaneBackground(HDC hDC, const RECT* lprc)
{
    if (!hDC || !lprc)
        return;
    if (lprc->right <= lprc->left || lprc->bottom <= lprc->top)
        return;
    if (m_config.imageList.empty())
        return;

    HWND hWnd = nullptr;
    HWND hRootWnd = nullptr;
    int imgIndex = 0;
    SIZE lastRootSize{ 0, 0 };
    POINT lastOffset{ 0, 0 };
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

        auto grpIt = m_threadGroups.find(thrIt->second);
        if (grpIt == m_threadGroups.end())
            return;

        auto wndIt = grpIt->second.wnds.find(hWnd);
        if (wndIt == grpIt->second.wnds.end())
            return;

        imgIndex = grpIt->second.imgIndex;
        hRootWnd = wndIt->second.hRootWnd;
        lastRootSize = wndIt->second.lastRootSize;
        lastOffset = wndIt->second.lastOffset;
        hasLastBounds = wndIt->second.hasLastBounds;
    }

    if (imgIndex < 0 || (size_t)imgIndex >= m_config.imageList.size())
        imgIndex = 0;

    BitmapGDI* pBgBmp = m_config.imageList[imgIndex].bmp;
    if (!pBgBmp || !pBgBmp->pMem || pBgBmp->Size.cx <= 0 || pBgBmp->Size.cy <= 0)
        return;

    if (!hRootWnd || !IsWindow(hRootWnd))
        hRootWnd = hWnd;

    RECT rootRc{};
    if (!GetClientRect(hRootWnd, &rootRc))
        return;

    SIZE rootSize = { rootRc.right - rootRc.left, rootRc.bottom - rootRc.top };
    if (rootSize.cx <= 0 || rootSize.cy <= 0)
        return;

    // 计算当前栏位(左/中/右)相对于三栏主容器左上角的像素偏移
    POINT offset = { 0, 0 };
    if (hWnd != hRootWnd)
        MapWindowPoints(hWnd, hRootWnd, &offset, 1);

    // 主容器尺寸变化或拖动分隔条导致偏移变化时，触发本栏重绘防止残留撕裂
    if (!hasLastBounds ||
        lastRootSize.cx != rootSize.cx ||
        lastRootSize.cy != rootSize.cy ||
        lastOffset.x != offset.x ||
        lastOffset.y != offset.y)
    {
        bool needInvalidate = hasLastBounds && (m_config.imgPosMode != 0);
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
                        wndIt->second.hasLastBounds = true;
                    }
                }
            }
        }
        if (needInvalidate)
            InvalidateRect(hWnd, NULL, TRUE);
    }

    // 基于三栏共同主容器的完整尺寸计算大图位置
    POINT rootPos = { 0, 0 };
    SIZE dstSize = { pBgBmp->Size.cx, pBgBmp->Size.cy };
    switch (m_config.imgPosMode)
    {
    case 0://左上
        rootPos = { 0, 0 };
        break;
    case 1://右上
        rootPos.x = rootSize.cx - pBgBmp->Size.cx;
        rootPos.y = 0;
        break;
    case 2://左下
        rootPos.x = 0;
        rootPos.y = rootSize.cy - pBgBmp->Size.cy;
        break;
    case 3://右下
        rootPos.x = rootSize.cx - pBgBmp->Size.cx;
        rootPos.y = rootSize.cy - pBgBmp->Size.cy;
        break;
    case 4://居中正常显示
        rootPos.x = (rootSize.cx - pBgBmp->Size.cx) >> 1;
        rootPos.y = (rootSize.cy - pBgBmp->Size.cy) >> 1;
        break;
    case 5://缩放
        rootPos.x = 0;
        rootPos.y = 0;
        dstSize = { rootSize.cx, rootSize.cy };
        break;
    case 6://缩放并填充
        {
            static auto calcAspectRatio = [](int fromWidth, int fromHeight, int toWidthOrHeight, bool isWidth)
            {
                if (isWidth) {
                    return (int)std::round(((float)fromHeight * ((float)toWidthOrHeight / (float)fromWidth)));
                }
                else {
                    return (int)std::round(((float)fromWidth * ((float)toWidthOrHeight / (float)fromHeight)));
                }
            };

            //按高等比例拉伸
            int newWidth = calcAspectRatio(pBgBmp->Size.cx, pBgBmp->Size.cy, rootSize.cy, false);
            int newHeight = rootSize.cy;

            rootPos.x = newWidth - rootSize.cx;
            rootPos.x /= 2;//居中
            if (rootPos.x != 0) rootPos.x = -rootPos.x;
            rootPos.y = 0;

            //按高不足以填充宽 按宽
            if (newWidth < rootSize.cx) {
                newWidth = rootSize.cx;
                newHeight = calcAspectRatio(pBgBmp->Size.cx, pBgBmp->Size.cy, rootSize.cx, true);
                rootPos.x = 0;
                rootPos.y = newHeight - rootSize.cy;
                rootPos.y /= 2;//居中
                if (rootPos.y != 0) rootPos.y = -rootPos.y;
            }
            dstSize = { newWidth, newHeight };
        }
        break;
    default:
        rootPos.x = rootSize.cx - pBgBmp->Size.cx;
        rootPos.y = rootSize.cy - pBgBmp->Size.cy;
        break;
    }

    // 减去当前子窗口在主容器中的偏移，实现左中右三栏像素级无缝衔接
    POINT pos = { rootPos.x - offset.x, rootPos.y - offset.y };

    SaveDC(hDC);
    IntersectClipRect(hDC, lprc->left, lprc->top, lprc->right, lprc->bottom);

    BLENDFUNCTION bf = { AC_SRC_OVER, 0, m_config.imgAlpha, AC_SRC_ALPHA };
    AlphaBlend(hDC, pos.x, pos.y, dstSize.cx, dstSize.cy, pBgBmp->pMem, 0, 0, pBgBmp->Size.cx, pBgBmp->Size.cy, bf);

    RestoreDC(hDC, -1);
}

/*
* ShellLoader
* 文件资源管理器创建窗口时会调用 我们可以在这里更新一下配置
*/
void OnWindowLoad()
{
    //如果按住ESC键则不加载扩展
    if (GetKeyState(VK_ESCAPE) < 0)
        return;

    //在开机的时候系统就会加载此动态库 那时候启用HOOK是会失败的 等创建窗口的时候再初始化HOOK
    if (!m_isInitHook)
    {
        CoInitialize(nullptr);
        //初始化 Gdiplus Init GdiPlus
        GdiplusStartupInput StartupInput;
        GdiplusStartup(&m_gdiplusToken, &StartupInput, NULL);

#ifdef _DEBUG
        AllocConsole();
        FILE* pOut = NULL;
        freopen_s(&pOut, "conout$", "w", stdout);
        freopen_s(&pOut, "conout$", "w", stderr);
        std::wcout.imbue(std::locale("chs"));
#endif
        //创建钩子 CreateHook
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
    if (m_config.isCustom)
    {
        std::wstring fileName = GetIniString(GetCurDllDir() + L"\\config.ini", std::move(path), L"img");
        if (fileName.empty())
            return;

        auto size = m_config.imageList.size();
        for (size_t i = 0; i < size; i++)
        {
            if (m_config.imageList[i].fileName == fileName)
            {
                std::vector<HWND> wndsToRefresh;
                {
                    std::lock_guard<std::mutex> lock(m_duiMutex);
                    auto grpIt = m_threadGroups.find(threadID);
                    if (grpIt != m_threadGroups.end())
                    {
                        grpIt->second.imgIndex = (int)i;
                        grpIt->second.hasImgIndex = true;
                        for (const auto& kv : grpIt->second.wnds)
                            wndsToRefresh.push_back(kv.first);
                    }
                }
                for (HWND hWnd : wndsToRefresh)
                    InvalidateRect(hWnd, NULL, TRUE);
                break;
            }
        }
    }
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

    if (hWnd && hWndParent)
    {
        std::wstring className = GetWindowClassName(hWnd);
        HWND hRootWnd = nullptr;
        bool isTreeView = false;

        if (IdentifyExplorerPane(hWnd, hWndParent, className, hRootWnd, isTreeView))
        {
            DWORD tid = GetCurrentThreadId();
            std::lock_guard<std::mutex> lock(m_duiMutex);
            auto& group = m_threadGroups[tid];
            if (!group.hasImgIndex)
            {
                auto imgSize = m_config.imageList.size();
                if (m_config.isRandom && imgSize > 0)
                    group.imgIndex = (int)(M_RAND % imgSize);
                else
                    group.imgIndex = 0;
                group.hasImgIndex = true;
            }

            TrackedWndInfo info;
            info.hRootWnd = hRootWnd;
            info.isTreeView = isTreeView;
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
                    if (m_threadGroups.empty())
                        m_isRefreshCfg = false;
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
    DrawPaneBackground(hDC, lprc);
    return ret;
}

HDC MyCreateCompatibleDC(HDC hDC)
{
    HDC retDC = _CreateCompatibleDC_(hDC);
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
    int ret = _ScrollWindowEx_(hWnd, dx, dy, prcScroll, prcClip, hrgnUpdate, prcUpdate, flags);
    if (hWnd)
    {
        bool needRepaint = false;
        {
            std::lock_guard<std::mutex> lock(m_duiMutex);
            auto thrIt = m_hwndToThread.find(hWnd);
            if (thrIt != m_hwndToThread.end())
            {
                auto grpIt = m_threadGroups.find(thrIt->second);
                if (grpIt != m_threadGroups.end())
                {
                    auto wndIt = grpIt->second.wnds.find(hWnd);
                    if (wndIt != grpIt->second.wnds.end() && wndIt->second.isTreeView)
                        needRepaint = true;
                }
            }
        }
        if (needRepaint)
            InvalidateRect(hWnd, NULL, FALSE);
    }
    return ret;
}