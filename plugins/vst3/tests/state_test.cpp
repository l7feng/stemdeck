//-----------------------------------------------------------------------------
// StemDeck VST3 壳——状态块与取值换算的无界面单测。
//
// 不依赖 VST3 SDK、不开窗口：直接编 stemdeckstate.cpp + 本文件，
// 由 CMake 的 stemdeck_state_test 目标跑（ctest 或直接执行）。
//-----------------------------------------------------------------------------
#include "stemdeckstate.h"
#include "stemdecktracks.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace StemDeck;

namespace {

int g_total = 0;
int g_failed = 0;

#define CHECK(cond)                                                                      \
	do                                                                                   \
	{                                                                                    \
		++g_total;                                                                       \
		if (!(cond))                                                                     \
		{                                                                                \
			++g_failed;                                                                  \
			std::printf ("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                 \
		}                                                                                \
	} while (0)

void putInt32 (std::vector<uint8_t>& out, int32_t value)
{
	const uint32_t bits = static_cast<uint32_t> (value);
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((bits >> (8 * i)) & 0xFFu));
}

void putUInt32 (std::vector<uint8_t>& out, uint32_t bits)
{
	for (int i = 0; i < 4; ++i)
		out.push_back (static_cast<uint8_t> ((bits >> (8 * i)) & 0xFFu));
}

// 一块「当前布局、字段都合法」的字节，测试里按需改字段。
std::vector<uint8_t> makeBlock (int32_t major, int32_t minor, int32_t model, uint32_t mask,
                                int32_t quality, int32_t device, int32_t overwrite,
                                const std::string& dir)
{
	std::vector<uint8_t> bytes;
	putInt32 (bytes, major);
	putInt32 (bytes, minor);
	putInt32 (bytes, model);
	putUInt32 (bytes, mask);
	putInt32 (bytes, quality);
	putInt32 (bytes, device);
	putInt32 (bytes, overwrite);
	putUInt32 (bytes, static_cast<uint32_t> (dir.size ()));
	bytes.insert (bytes.end (), dir.begin (), dir.end ());
	return bytes;
}

//------------------------------------------------------------------------
void testRoundTrip ()
{
	State in;
	in.modelIndex = 2;                    // Demucs
	in.tracksMask = (1u << 3) | (1u << 5); // 人声 + 鼓
	in.quality = 1;
	in.device = 1;
	in.overwrite = true;
	in.outputDir = "D:/My-Temporary/分轨台输出/测试 工程";

	std::vector<uint8_t> bytes;
	std::string note;
	CHECK (encodeState (in, bytes, note));
	CHECK (bytes.size () == 8 * 4 + in.outputDir.size ());
	CHECK (note.empty ());

	State out;
	std::string decodeNote;
	CHECK (decodeState (bytes.data (), bytes.size (), out, decodeNote) == DecodeStatus::Ok);
	CHECK (decodeNote.empty ());
	CHECK (out.modelIndex == in.modelIndex);
	CHECK (out.tracksMask == in.tracksMask);
	CHECK (out.quality == in.quality);
	CHECK (out.device == in.device);
	CHECK (out.overwrite == in.overwrite);
	CHECK (out.outputDir == in.outputDir);
}

//------------------------------------------------------------------------
void testDefaults ()
{
	State fresh;
	CHECK (fresh.modelIndex == 0);
	CHECK (fresh.tracksMask == kTracksAllMask);
	CHECK (fresh.quality == 0);
	CHECK (fresh.device == 0);
	CHECK (fresh.overwrite == false);
	CHECK (fresh.outputDir.empty ());

	std::vector<uint8_t> bytes;
	std::string note;
	CHECK (encodeState (fresh, bytes, note));
	State out;
	CHECK (decodeState (bytes.data (), bytes.size (), out, note) == DecodeStatus::Ok);
	CHECK (out.tracksMask == kTracksAllMask);
	CHECK (out.outputDir.empty ());
}

//------------------------------------------------------------------------
void testLegacyV1 ()
{
	std::vector<uint8_t> bytes;
	putInt32 (bytes, 1); // M1 的 version
	putInt32 (bytes, 2); // modelIndex = Demucs

	State out;
	std::string note;
	CHECK (decodeState (bytes.data (), bytes.size (), out, note) == DecodeStatus::OkLegacyV1);
	CHECK (out.modelIndex == 2);
	CHECK (out.tracksMask == kTracksAllMask);
	CHECK (out.quality == 0);
	CHECK (out.device == 0);
	CHECK (out.overwrite == false);
	CHECK (!note.empty ());

	// 只有 4 字节：M1 布局也读不出引擎下标。
	std::vector<uint8_t> shortBlock;
	putInt32 (shortBlock, 1);
	CHECK (decodeState (shortBlock.data (), shortBlock.size (), out, note) ==
	       DecodeStatus::Corrupt);
}

//------------------------------------------------------------------------
void testUnsupportedMajor ()
{
	const std::vector<uint8_t> bytes = makeBlock (3, 0, 0, kTracksAllMask, 0, 0, 0, "");
	State out;
	std::string note;
	CHECK (decodeState (bytes.data (), bytes.size (), out, note) ==
	       DecodeStatus::UnsupportedMajor);
	CHECK (!note.empty ());
	// 整块拒绝：out 必须是默认值，不能被部分污染。
	CHECK (out.modelIndex == 0);
	CHECK (out.tracksMask == kTracksAllMask);
	CHECK (out.outputDir.empty ());
}

//------------------------------------------------------------------------
void testHigherMinorIgnoresTail ()
{
	std::vector<uint8_t> bytes = makeBlock (kStateMajor, kStateMinor + 1, 1, 1u << 0, 0, 0, 0,
	                                        "D:/out");
	// 尾部追加本插件不认识的字段。
	putInt32 (bytes, 0x12345678);
	putInt32 (bytes, 0x0BADF00D);

	State out;
	std::string note;
	CHECK (decodeState (bytes.data (), bytes.size (), out, note) == DecodeStatus::Ok);
	CHECK (out.modelIndex == 1);
	CHECK (out.outputDir == "D:/out");
	CHECK (!note.empty ());
}

//------------------------------------------------------------------------
void testCorrupt ()
{
	State out;
	std::string note;

	// 整块过短
	const std::vector<uint8_t> tiny = {1, 2, 3};
	CHECK (decodeState (tiny.data (), tiny.size (), out, note) == DecodeStatus::Corrupt);

	// 空指针
	CHECK (decodeState (nullptr, 0, out, note) == DecodeStatus::Corrupt);

	// 字段被截断（少一个 int32）
	std::vector<uint8_t> cut = makeBlock (kStateMajor, kStateMinor, 0, kTracksAllMask, 0, 0, 0, "");
	cut.resize (cut.size () - 5);
	CHECK (decodeState (cut.data (), cut.size (), out, note) == DecodeStatus::Corrupt);

	// 输出目录长度字段越界
	std::vector<uint8_t> huge = makeBlock (kStateMajor, kStateMinor, 0, kTracksAllMask, 0, 0, 0, "");
	huge[28] = 0xFF;
	huge[29] = 0xFF;
	huge[30] = 0xFF;
	huge[31] = 0x7F;
	CHECK (decodeState (huge.data (), huge.size (), out, note) == DecodeStatus::Corrupt);

	// 输出目录不是合法 UTF-8（孤立的续字节）
	std::vector<uint8_t> badUtf8 = makeBlock (kStateMajor, kStateMinor, 0, kTracksAllMask, 0, 0, 0,
	                                         std::string ("\x80\x80"));
	CHECK (decodeState (badUtf8.data (), badUtf8.size (), out, note) == DecodeStatus::Corrupt);

	// 声明的目录长度比实际长
	std::vector<uint8_t> lying = makeBlock (kStateMajor, kStateMinor, 0, kTracksAllMask, 0, 0, 0,
	                                        "ab");
	lying[28] = 9;
	CHECK (decodeState (lying.data (), lying.size (), out, note) == DecodeStatus::Corrupt);
}

//------------------------------------------------------------------------
void testClampAndMask ()
{
	// 引擎下标 99、质量 -3、设备 7、轨道位含未知位。
	const std::vector<uint8_t> bytes =
	    makeBlock (kStateMajor, kStateMinor, 99, 0xFFFFu, -3, 7, 1, "D:/out");

	State out;
	std::string note;
	CHECK (decodeState (bytes.data (), bytes.size (), out, note) == DecodeStatus::Ok);
	CHECK (out.modelIndex == static_cast<int32_t> (kModelCount) - 1);
	CHECK (out.quality == 0);
	CHECK (out.device == static_cast<int32_t> (kDeviceCount) - 1);
	CHECK (out.tracksMask == kTracksAllMask);
	CHECK (out.overwrite == true);
	CHECK (!note.empty ());
}

//------------------------------------------------------------------------
void testEncodeRejects ()
{
	State tooLong;
	tooLong.outputDir.assign (kMaxOutDirBytes + 1, 'a');
	std::vector<uint8_t> bytes;
	std::string note;
	CHECK (!encodeState (tooLong, bytes, note));
	CHECK (bytes.empty ());
	CHECK (!note.empty ());

	State badUtf8;
	badUtf8.outputDir = std::string ("\xC3\x28"); // 截断的两字节序列
	CHECK (!encodeState (badUtf8, bytes, note));

	State exactly;
	exactly.outputDir.assign (kMaxOutDirBytes, 'a');
	CHECK (encodeState (exactly, bytes, note));
	CHECK (bytes.size () == 8 * 4 + kMaxOutDirBytes);
}

//------------------------------------------------------------------------
void testUtf8Validator ()
{
	const auto valid = [] (const char* s) {
		return isValidUtf8 (reinterpret_cast<const uint8_t*> (s), std::strlen (s));
	};
	CHECK (valid (""));
	CHECK (valid ("abc"));
	CHECK (valid ("\xE5\x88\x86\xE8\xBD\xA8"));         // 分轨
	CHECK (valid ("\xF0\x9F\x8E\xB5"));                 // U+1F3B5
	CHECK (!valid ("\x80"));                            // 孤立续字节
	CHECK (!valid ("\xC3"));                            // 截断
	CHECK (!valid ("\xC0\xAF"));                        // 过长编码
	CHECK (!valid ("\xED\xA0\x80"));                    // 代理区
	CHECK (!valid ("\xF5\x80\x80\x80"));                // 超出 U+10FFFF
}

//------------------------------------------------------------------------
void testIndexConversion ()
{
	// 与 SDK 的 FromNormalized／ToNormalized 口径一致：下标＝floor(归一化×条目数)，上限条目数-1。
	CHECK (indexFromNormalized (0.0, 3) == 0);
	CHECK (indexFromNormalized (0.5, 3) == 1);
	CHECK (indexFromNormalized (1.0, 3) == 2);
	CHECK (indexFromNormalized (0.99, 3) == 2);
	CHECK (indexFromNormalized (0.34, 3) == 1);
	CHECK (indexFromNormalized (0.33, 3) == 0);
	CHECK (indexFromNormalized (1.0, 2) == 1);
	CHECK (indexFromNormalized (0.4, 2) == 0);
	CHECK (indexFromNormalized (-1.0, 3) == 0); // 负值钳到 0
	CHECK (indexFromNormalized (2.0, 3) == 2);  // 超 1 钳到上限
	CHECK (indexFromNormalized (std::nan (""), 3) == 0); // NaN 当 0

	CHECK (normalizedFromIndex (0, 3) == 0.0);
	CHECK (normalizedFromIndex (1, 3) == 0.5);
	CHECK (normalizedFromIndex (2, 3) == 1.0);
	CHECK (normalizedFromIndex (9, 3) == 1.0);
	CHECK (normalizedFromIndex (-1, 3) == 0.0);
	CHECK (normalizedFromIndex (1, 2) == 1.0);

	// 每个表都能来回换算。
	for (size_t count : {kModelCount, kQualityCount, kDeviceCount, size_t (2)})
	{
		for (int32_t i = 0; i < static_cast<int32_t> (count); ++i)
			CHECK (indexFromNormalized (normalizedFromIndex (i, count), count) == i);
	}

	CHECK (clampIndex (-5, 3) == 0);
	CHECK (clampIndex (7, 3) == 2);
	CHECK (clampIndex (1, 3) == 1);
}

//------------------------------------------------------------------------
void testTables ()
{
	// 轨道位必须互不重叠、合起来等于 kTracksAllMask。
	uint32_t union_ = 0;
	for (size_t i = 0; i < kTrackCount; ++i)
	{
		CHECK ((union_ & kTracks[i].mask) == 0);
		union_ |= kTracks[i].mask;
		CHECK (kTracks[i].mask != 0);
	}
	CHECK (union_ == kTracksAllMask);

	// 每个引擎声明的轨道必须都在轨道表里。
	for (size_t m = 0; m < kModelCount; ++m)
	{
		CHECK (kModels[m].tracksMask != 0);
		CHECK ((kModels[m].tracksMask & ~kTracksAllMask) == 0);
	}

	// Bandit 三轨：speech / music / sfx。
	CHECK (kModels[0].tracksMask == ((1u << 0) | (1u << 1) | (1u << 2)));
	CHECK (std::string (kModels[0].defaultModelId) == "bandit_multi");
}

} // namespace

//------------------------------------------------------------------------
int main ()
{
	testRoundTrip ();
	testDefaults ();
	testLegacyV1 ();
	testUnsupportedMajor ();
	testHigherMinorIgnoresTail ();
	testCorrupt ();
	testClampAndMask ();
	testEncodeRejects ();
	testUtf8Validator ();
	testIndexConversion ();
	testTables ();

	std::printf ("stemdeck_state_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
