/*
* Hook函数声明
*
* Author: Maple
* date: 2021-7-13 Create
* Copyright winmoes.com
*/

#pragma once
#include "framework.h"
#include <uxtheme.h>
#include <string>

#define CreateMHook(fun, mfun, ofun, index) \
if (MH_CreateHook(&fun, &mfun, (LPVOID*)&ofun) != MH_OK) \
MessageBoxW(0, (L"Failed to create hook <" + std::to_wstring(index)).c_str(), L"MTweaker Error", MB_ICONERROR | MB_OK) \

//Hook的原始函数
#pragma region Original Function

typedef HWND(WINAPI* O_CreateWindowExW)(DWORD, LPCWSTR, LPCWSTR, DWORD,
    int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
O_CreateWindowExW _CreateWindowExW_ = nullptr;

typedef BOOL(WINAPI* O_DestroyWindow)(HWND);
O_DestroyWindow _DestroyWindow_ = nullptr;

typedef HDC(WINAPI* O_BeginPaint)(HWND, LPPAINTSTRUCT);
O_BeginPaint _BeginPaint_ = nullptr;

typedef BOOL(WINAPI* O_EndPaint)(HWND, const PAINTSTRUCT*);
O_EndPaint _EndPaint_ = nullptr;

typedef int(WINAPI* O_FillRect)(HDC, const RECT*, HBRUSH);
O_FillRect _FillRect_ = nullptr;

typedef HDC(WINAPI* O_CreateCompatibleDC)(HDC);
O_CreateCompatibleDC _CreateCompatibleDC_ = nullptr;

typedef BOOL(WINAPI* O_DeleteDC)(HDC);
O_DeleteDC _DeleteDC_ = nullptr;

typedef HPAINTBUFFER(WINAPI* O_BeginBufferedPaint)(HDC, const RECT*, BP_BUFFERFORMAT, BP_PAINTPARAMS*, HDC*);
O_BeginBufferedPaint _BeginBufferedPaint_ = nullptr;

typedef HRESULT(WINAPI* O_EndBufferedPaint)(HPAINTBUFFER, BOOL);
O_EndBufferedPaint _EndBufferedPaint_ = nullptr;

typedef BOOL(WINAPI* O_ExtTextOutW)(HDC, int, int, UINT, const RECT*, LPCWSTR, UINT, const INT*);
O_ExtTextOutW _ExtTextOutW_ = nullptr;

typedef int(WINAPI* O_ScrollWindowEx)(HWND, int, int, const RECT*, const RECT*, HRGN, LPRECT, UINT);
O_ScrollWindowEx _ScrollWindowEx_ = nullptr;

#pragma endregion

extern HWND MyCreateWindowExW(DWORD, LPCWSTR, LPCWSTR, DWORD,
    int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);

extern BOOL MyDestroyWindow(HWND);

extern HDC MyBeginPaint(HWND, LPPAINTSTRUCT);

extern BOOL MyEndPaint(HWND, const PAINTSTRUCT*);

extern int MyFillRect(HDC, const RECT*, HBRUSH);

extern HDC MyCreateCompatibleDC(HDC);

extern BOOL MyDeleteDC(HDC);

extern HPAINTBUFFER WINAPI MyBeginBufferedPaint(HDC, const RECT*, BP_BUFFERFORMAT, BP_PAINTPARAMS*, HDC*);

extern HRESULT WINAPI MyEndBufferedPaint(HPAINTBUFFER, BOOL);

extern BOOL WINAPI MyExtTextOutW(HDC, int, int, UINT, const RECT*, LPCWSTR, UINT, const INT*);

extern int WINAPI MyScrollWindowEx(HWND, int, int, const RECT*, const RECT*, HRGN, LPRECT, UINT);