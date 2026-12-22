/*
* WinAPI声明
*
* Author: Maple
* date: 2021-7-13 Create
* Copyright winmoes.com
*/

#include "framework.h"
#include "WinAPI.h"
#include <io.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")

void Log(std::wstring log)
{
	OutputDebugStringW((L"\n[Debug]: " + log).c_str());
}

void Log(int log)
{
	Log(std::to_wstring(log));
}

std::wstring GetCurDllDir()
{
	wchar_t sPath[MAX_PATH] = {};
	GetModuleFileNameW(g_hModule, sPath, MAX_PATH);
	std::wstring path = sPath;
	auto pos = path.rfind(L"\\");
	if (pos != std::wstring::npos)
		path = path.substr(0, pos);

	return path;
}

bool FileIsExist(std::wstring FilePath)
{
	WIN32_FIND_DATA FindFileData;
	HANDLE hFind;
	hFind = FindFirstFileW(FilePath.c_str(), &FindFileData);
	if (hFind != INVALID_HANDLE_VALUE) {
		FindClose(hFind);
		return true;
	}
	return false;
}

std::wstring GetWindowTitle(HWND hWnd)
{
	int size = GetWindowTextLengthW(hWnd);
	if (size <= 0)
		return std::wstring();
	std::wstring text(size + 1, L'\0');
	int len = GetWindowTextW(hWnd, &text[0], size + 1);
	text.resize(len > 0 ? len : 0);
	return text;
}

std::wstring GetWindowClassName(HWND hWnd)
{
	if (!hWnd)
		return std::wstring();
	wchar_t text[MAX_PATH] = {};
	int len = GetClassNameW(hWnd, text, MAX_PATH);
	return std::wstring(text, len > 0 ? len : 0);
}

std::wstring GetIniString(std::wstring FilePath, std::wstring AppName, std::wstring KeyName)
{
	wchar_t stackBuf[512];
	DWORD readLen = GetPrivateProfileStringW(AppName.c_str(), KeyName.c_str(), L"", stackBuf, 512, FilePath.c_str());
	if (readLen < 510)
		return std::wstring(stackBuf, readLen);

	DWORD bufLen = 2048;
	while (bufLen <= 65536)
	{
		std::wstring data(bufLen, L'\0');
		readLen = GetPrivateProfileStringW(AppName.c_str(), KeyName.c_str(), L"", &data[0], bufLen, FilePath.c_str());
		if (readLen < bufLen - 2)
		{
			data.resize(readLen);
			return data;
		}
		bufLen *= 2;
	}
	return std::wstring();
}

void EnumFiles(std::wstring path, std::wstring append, std::vector<std::wstring>& fileList)
{
	//文件句柄 
	intptr_t  hFile = 0;
	//文件信息 
	struct _wfinddata_t fileinfo;
	std::wstring p;
	if ((hFile = _wfindfirst(p.assign(path).append(L"\\" + append).c_str(), &fileinfo)) != -1)
	{
		do
		{
			if (!(fileinfo.attrib & _A_SUBDIR))
			{
				std::wstring path_ = path + L"\\";
				path_ += fileinfo.name;
				fileList.push_back(path_);
			}
		} while (_wfindnext(hFile, &fileinfo) == 0);
		_findclose(hFile);
	}
}

std::wstring GetFileName(std::wstring path)
{
	std::wstring::size_type iPos = path.find_last_of('\\') + 1;

	return path.substr(iPos, path.length() - iPos).c_str();
}

size_t GetFileSize(std::wstring path)
{
	WIN32_FILE_ATTRIBUTE_DATA fileInfo;

	// 获取文件信息
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fileInfo))
	{
		return (size_t)-1; // 获取文件信息失败
	}

	// 计算文件大小
	ULARGE_INTEGER fileSize;
	fileSize.HighPart = fileInfo.nFileSizeHigh;
	fileSize.LowPart = fileInfo.nFileSizeLow;

	return fileSize.QuadPart;
}

BitmapGDI::BitmapGDI(std::wstring path)
{
	//这样加载是为了防止文件被占用
	FILE* file = nullptr;
	_wfopen_s(&file, path.c_str(), L"rb");
	if (!file)
		return;

	fseek(file, 0L, SEEK_END);
	long len = ftell(file);
	rewind(file);
	if (len <= 0)
	{
		fclose(file);
		return;
	}

	std::vector<BYTE> data((size_t)len);
	size_t readBytes = fread(data.data(), 1, (size_t)len, file);
	fclose(file);
	if (readBytes == 0)
		return;

	IStream* stream = SHCreateMemStream(data.data(), (UINT)readBytes);
	if (!stream)
		return;

	// 解码期间保持 stream 存活，解码完直接写入独立的 32 位 DIBSection，彻底脱离 IStream
	Gdiplus::Bitmap* tmpSrc = Gdiplus::Bitmap::FromStream(stream);
	if (tmpSrc && tmpSrc->GetLastStatus() == Gdiplus::Ok)
	{
		UINT w = tmpSrc->GetWidth();
		UINT h = tmpSrc->GetHeight();
		if (w > 0 && h > 0 && w <= 16384 && h <= 16384)
		{
			BITMAPINFO bmi{};
			bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			bmi.bmiHeader.biWidth = (LONG)w;
			bmi.bmiHeader.biHeight = -(LONG)h; // top-down，与 Gdiplus 行顺序一致
			bmi.bmiHeader.biPlanes = 1;
			bmi.bmiHeader.biBitCount = 32;
			bmi.bmiHeader.biCompression = BI_RGB;

			void* bits = nullptr;
			HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (hBmp && bits)
			{
				memset(bits, 0, (size_t)w * (size_t)h * 4);
				{
					Gdiplus::Bitmap dst((INT)w, (INT)h, (INT)(w * 4), PixelFormat32bppPARGB, (BYTE*)bits);
					if (dst.GetLastStatus() == Gdiplus::Ok)
					{
						Gdiplus::Graphics g(&dst);
						g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
						g.SetInterpolationMode(Gdiplus::InterpolationModeNearestNeighbor);
						g.DrawImage(tmpSrc, 0, 0, (INT)w, (INT)h);
						g.Flush(Gdiplus::FlushIntentionSync);
					}
				}

				HDC hMem = CreateCompatibleDC(nullptr);
				if (hMem)
				{
					SelectObject(hMem, hBmp);
					pMem = hMem;
					pBmp = hBmp;
					Size = { (LONG)w, (LONG)h };
				}
				else
				{
					DeleteObject(hBmp);
				}
			}
			else if (hBmp)
			{
				DeleteObject(hBmp);
			}
		}
	}

	delete tmpSrc;
	stream->Release();
	src = nullptr;
}

BitmapGDI::~BitmapGDI()
{
	delete src;
	if (pMem)
		DeleteDC(pMem);
	if (pBmp)
		DeleteObject(pBmp);
}
