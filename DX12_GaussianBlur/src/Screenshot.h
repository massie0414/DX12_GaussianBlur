#pragma once

// 画像を PNG ファイルに保存する（WIC 使用）。--capture オプションのスクリーンショット保存で使う。

#include <windows.h>

#include <string>

// pixels: 24bit BGR、stride: 1 行のバイト数
void SavePngBgr24(const std::wstring& path, UINT width, UINT height, const BYTE* pixels, UINT stride);
