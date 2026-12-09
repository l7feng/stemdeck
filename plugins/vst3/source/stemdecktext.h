//-----------------------------------------------------------------------------
// StemDeck VST3 壳——文本小工具（纯 C++，不引 SDK）。
//
// 状态块与服务消息都按 UTF-8 走，这里只放一处合法性判定，
// 免得「状态块里的 UTF-8 口径」和「JSON 字符串里的 UTF-8 口径」各写一遍而走偏。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace StemDeck {

// 严格 UTF-8：拒绝孤立续字节、截断序列、过长编码、代理区与超出 U+10FFFF 的码点。
bool isValidUtf8 (const uint8_t* data, size_t size);

inline bool isValidUtf8 (std::string_view text)
{
	return isValidUtf8 (reinterpret_cast<const uint8_t*> (text.data ()), text.size ());
}

// 把一个 Unicode 码点追加成 UTF-8。调用方保证 cp 是合法标量值。
void appendUtf8 (std::string& out, uint32_t cp);

// 把任意字节串洗成合法 UTF-8：非法字节／非法序列一律换成 U+FFFD。
// 用于「要往外发字符串，但来源不保证是合法 UTF-8」的场合（例如从宿主拿到的路径）。
std::string sanitizeUtf8 (std::string_view text);

// UTF-8 → UTF-16（宿主参数标题／列表条目要用 UTF-16 缓冲区）。
// 非法字节按 U+FFFD 处理，与 sanitizeUtf8 同口径；代理对按标准拆成两个 char16。
std::u16string utf8ToUtf16 (std::string_view text);

} // namespace StemDeck
