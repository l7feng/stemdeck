//-----------------------------------------------------------------------------
// StemDeck VST3 壳——严格 JSON 的无界面单测。
//
// 不依赖 VST3 SDK、不开窗口：直接编 stemdeckjson.cpp + stemdecktext.cpp + 本文件。
//-----------------------------------------------------------------------------
#include "stemdeckjson.h"
#include "stemdecktext.h"

#include <cmath>
#include <cstdio>
#include <string>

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

bool parses (const std::string& text, JsonValue& out)
{
	std::string error;
	return parseJson (text, out, error);
}

bool rejects (const std::string& text)
{
	JsonValue out;
	std::string error;
	const bool ok = parseJson (text, out, error);
	if (ok)
	{
		std::printf ("  期望被拒绝却解析成功：%s\n", text.c_str ());
		return false;
	}
	return !error.empty ();
}

//------------------------------------------------------------------------
void testPrimitives ()
{
	JsonValue value;

	CHECK (parses ("null", value));
	CHECK (value.isNull ());

	CHECK (parses ("true", value));
	CHECK (value.isBool () && value.asBool ());

	CHECK (parses ("false", value));
	CHECK (value.isBool () && !value.asBool ());

	CHECK (parses ("0", value));
	CHECK (value.isNumber () && value.asNumber () == 0.0);

	CHECK (parses ("-12.5", value));
	CHECK (value.asNumber () == -12.5);

	CHECK (parses ("1e3", value));
	CHECK (value.asNumber () == 1000.0);

	CHECK (parses ("\"abc\"", value));
	CHECK (value.isString () && value.asString () == "abc");

	CHECK (parses ("[]", value));
	CHECK (value.isArray () && value.items ().empty ());

	CHECK (parses ("{}", value));
	CHECK (value.isObject () && value.members ().empty ());

	// 空白容忍
	CHECK (parses ("  \t\r\n{\"a\" : 1}\n ", value));
	CHECK (value.numberOr ("a") == 1.0);

	// 类型不对时给 fallback，不抛异常
	CHECK (parses ("\"x\"", value));
	CHECK (value.asNumber (-1.0) == -1.0);
	CHECK (value.asBool (true) == true);
	CHECK (value.asInt (7) == 7);
	CHECK (value.items ().empty ());
	CHECK (value.members ().empty ());
	CHECK (value.find ("a") == nullptr);
}

//------------------------------------------------------------------------
void testStructures ()
{
	JsonValue value;
	const std::string text =
	    "{\"v\":1,\"id\":\"c1-abc\",\"ok\":true,\"result\":{\"job_id\":\"job-1\","
	    "\"progress\":{\"done\":3,\"total\":10,\"percent\":30.0,\"eta\":null},"
	    "\"outputs\":[{\"key\":\"speech\",\"path\":\"D:/out/a_speech.wav\"},"
	    "{\"key\":\"music\",\"path\":\"D:/out/a_music.wav\"}],"
	    "\"warnings\":[\"请求 cuda 实际跑 cpu\"]}}";
	CHECK (parses (text, value));
	CHECK (value.isObject ());
	CHECK (value.intOr ("v") == 1);
	CHECK (value.stringOr ("id") == "c1-abc");
	CHECK (value.boolOr ("ok"));

	const JsonValue* result = value.find ("result");
	CHECK (result != nullptr);
	CHECK (result->stringOr ("job_id") == "job-1");

	const JsonValue* progress = result->find ("progress");
	CHECK (progress != nullptr);
	CHECK (progress->numberOr ("percent") == 30.0);
	CHECK (progress->find ("eta") != nullptr);
	CHECK (progress->find ("eta")->isNull ());

	const JsonValue* outputs = result->find ("outputs");
	CHECK (outputs != nullptr && outputs->isArray () && outputs->items ().size () == 2);
	CHECK (outputs->items ()[0].stringOr ("key") == "speech");
	CHECK (outputs->items ()[1].stringOr ("path") == "D:/out/a_music.wav");

	const JsonValue* warnings = result->find ("warnings");
	CHECK (warnings != nullptr && warnings->items ().size () == 1);
	CHECK (warnings->items ()[0].asString () == "请求 cuda 实际跑 cpu");

	// 成员顺序保持原样（序列化要按这个顺序发出去）。
	CHECK (value.members ().size () == 4);
	CHECK (value.members ()[0].key == "v");
	CHECK (value.members ()[1].key == "id");
	CHECK (value.members ()[2].key == "ok");
	CHECK (value.members ()[3].key == "result");

	// 缺失的键给 fallback
	CHECK (value.stringOr ("nope", "fb") == "fb");
	CHECK (value.numberOr ("nope", 2.5) == 2.5);
	CHECK (value.boolOr ("nope", true) == true);
	CHECK (value.intOr ("nope", -3) == -3);
}

//------------------------------------------------------------------------
void testStrictRejects ()
{
	CHECK (rejects (""));                 // 空输入
	CHECK (rejects ("   "));              // 只有空白
	CHECK (rejects ("{\"a\":1} x"));      // 尾部多余内容
	CHECK (rejects ("{\"a\":1}{"));        // 两个文档
	CHECK (rejects ("{\"a\":1,}"));       // 尾逗号
	CHECK (rejects ("[1,2,]"));
	CHECK (rejects ("{a:1}"));            // 键没引号
	CHECK (rejects ("{'a':1}"));          // 单引号
	CHECK (rejects ("// 注释\n{}"));
	CHECK (rejects ("{\"a\":1} // 注释"));
	CHECK (rejects ("\"abc"));            // 字符串没结束
	CHECK (rejects ("\"a\\qb\""));        // 未知转义
	CHECK (rejects ("\"a\\u12\""));       // \u 不完整
	CHECK (rejects ("\"a\\uZZZZ\""));     // \u 不是十六进制
	CHECK (rejects ("\"\\ud800\""));      // 孤立高代理
	CHECK (rejects ("\"\\udc00\""));      // 孤立低代理
	CHECK (rejects ("\"\\ud800\\u0041\"")); // 高代理后面不是低代理
	CHECK (rejects ("\"a\tb\""));         // 未转义的控制字符
	CHECK (rejects ("\"a\nb\""));
	CHECK (rejects ("01"));               // 前导零
	CHECK (rejects ("-01"));
	CHECK (rejects ("+1"));
	CHECK (rejects (".5"));
	CHECK (rejects ("1."));
	CHECK (rejects ("1e"));
	CHECK (rejects ("1e+"));
	CHECK (rejects ("NaN"));
	CHECK (rejects ("Infinity"));
	CHECK (rejects ("-Infinity"));
	CHECK (rejects ("[1 2]"));            // 缺逗号
	CHECK (rejects ("{\"a\" 1}"));        // 缺冒号
	CHECK (rejects ("[1,2"));             // 数组没结束
	CHECK (rejects ("{\"a\":1"));         // 对象没结束
	CHECK (rejects ("tru"));
	CHECK (rejects ("nul"));
	CHECK (rejects ("\"\\x41\""));        // JSON 没有 \x

	// 1e999 超出可表示范围：宁可报错，也不把一个假数字发给服务端。
	CHECK (rejects ("1e999"));
	CHECK (rejects ("-1e999"));

	// 非法 UTF-8 整块拒绝（字符串里是按字节搬的）。
	CHECK (rejects ("\"\\x80\""));
	CHECK (rejects (std::string ("{\"a\":\"\xC3\x28\"}")));
}

//------------------------------------------------------------------------
void testDepthLimit ()
{
	// 深度上限 64：超过就拒绝，不能把栈打爆。
	const std::string deep (static_cast<size_t> (kJsonMaxDepth) + 2, '[');
	const std::string close (static_cast<size_t> (kJsonMaxDepth) + 2, ']');
	CHECK (rejects (deep + close));

	const std::string shallow (static_cast<size_t> (kJsonMaxDepth) - 2, '[');
	const std::string shallowClose (static_cast<size_t> (kJsonMaxDepth) - 2, ']');
	JsonValue value;
	CHECK (parses (shallow + shallowClose, value));
	CHECK (value.isArray ());
}

//------------------------------------------------------------------------
void testDuplicateKeys ()
{
	JsonValue value;
	CHECK (parses ("{\"a\":1,\"b\":2,\"a\":3}", value));
	CHECK (value.members ().size () == 2);      // 不新增成员
	CHECK (value.members ()[0].key == "a");     // 位置保持第一次出现处
	CHECK (value.numberOr ("a") == 3.0);        // 值取后出现的（json.loads 口径）
	CHECK (value.numberOr ("b") == 2.0);
}

//------------------------------------------------------------------------
void testStrings ()
{
	JsonValue value;
	CHECK (parses ("\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"", value));
	CHECK (value.asString () == "\"\\/\b\f\n\r\t");

	// \u 转义 → UTF-8
	CHECK (parses ("\"\\u5206\\u8f68\"", value));
	CHECK (value.asString () == "\xE5\x88\x86\xE8\xBD\xA8");

	// 代理对
	CHECK (parses ("\"\\ud83c\\udfb5\"", value));
	CHECK (value.asString () == "\xF0\x9F\x8E\xB5");

	// 非 ASCII 原样保留（服务端 ensure_ascii=False）
	CHECK (parses ("\"分轨台\"", value));
	CHECK (value.asString () == "\xE5\x88\x86\xE8\xBD\xA8\xE5\x8F\xB0");
}

//------------------------------------------------------------------------
void testSerialize ()
{
	JsonValue object = JsonValue::makeObject ();
	object.set ("v", JsonValue::makeInt (1));
	object.set ("id", JsonValue::makeString ("c1-abc"));
	object.set ("ok", JsonValue::makeBool (true));
	object.set ("nothing", JsonValue ());
	JsonValue tracks = JsonValue::makeArray ();
	tracks.push (JsonValue::makeString ("speech"));
	tracks.push (JsonValue::makeString ("music"));
	object.set ("tracks", tracks);

	const std::string text = toJsonString (object);
	CHECK (text ==
	       "{\"v\":1,\"id\":\"c1-abc\",\"ok\":true,\"nothing\":null,\"tracks\":[\"speech\",\"music\"]}");

	// 数字：整数值写成整数形式，非整数保留精度
	CHECK (toJsonString (JsonValue::makeNumber (2.0)) == "2");
	CHECK (toJsonString (JsonValue::makeNumber (-0.0)) == "0");
	CHECK (toJsonString (JsonValue::makeNumber (0.5)) == "0.5");
	CHECK (toJsonString (JsonValue::makeNumber (1e21)) != "null");

	// 非有限值写 null（JSON 没有 NaN／Infinity）
	CHECK (toJsonString (JsonValue::makeNumber (std::nan (""))) == "null");
	CHECK (toJsonString (JsonValue::makeNumber (INFINITY)) == "null");

	// 字符串转义
	CHECK (toJsonString (JsonValue::makeString ("a\"b\\c")) == "\"a\\\"b\\\\c\"");
	CHECK (toJsonString (JsonValue::makeString ("a\nb\tc")) == "\"a\\nb\\tc\"");
	CHECK (toJsonString (JsonValue::makeString (std::string ("a\x01" "b"))) == "\"a\\u0001b\"");

	// 合法 UTF-8 原样输出
	CHECK (toJsonString (JsonValue::makeString ("分轨")) == "\"分轨\"");

	// 非法 UTF-8 洗成 U+FFFD，不能把坏字节发出去
	const std::string sanitized = toJsonString (JsonValue::makeString (std::string ("a\x80" "b")));
	CHECK (sanitized == "\"a\xEF\xBF\xBD" "b\"");

	// set 覆盖同名成员时不改位置
	JsonValue again = JsonValue::makeObject ();
	again.set ("a", JsonValue::makeInt (1));
	again.set ("b", JsonValue::makeInt (2));
	again.set ("a", JsonValue::makeInt (3));
	CHECK (toJsonString (again) == "{\"a\":3,\"b\":2}");

	// 非对象上 set 会转成对象（宁可多一个字段，也不要静默丢字段）
	JsonValue notObject = JsonValue::makeString ("x");
	notObject.set ("k", JsonValue::makeInt (1));
	CHECK (toJsonString (notObject) == "{\"k\":1}");

	// 非数组上 push 会转成数组
	JsonValue notArray = JsonValue::makeInt (5);
	notArray.push (JsonValue::makeInt (6));
	CHECK (toJsonString (notArray) == "[6]");
}

//------------------------------------------------------------------------
void testRoundTrip ()
{
	JsonValue original;
	CHECK (parses ("{\"msg\":\"分轨台\\n第二行\",\"n\":-1.25,\"list\":[1,2,{\"k\":null}],"
	               "\"flag\":false}",
	               original));
	const std::string text = toJsonString (original);
	JsonValue again;
	CHECK (parses (text, again));
	CHECK (again.stringOr ("msg") == original.stringOr ("msg"));
	CHECK (again.numberOr ("n") == original.numberOr ("n"));
	CHECK (again.boolOr ("flag") == false);
	const JsonValue* list = again.find ("list");
	CHECK (list != nullptr && list->items ().size () == 3);
	CHECK (list->items ()[2].find ("k") != nullptr);
	CHECK (list->items ()[2].find ("k")->isNull ());
	CHECK (toJsonString (again) == text); // 再序列化一次不变
}

//------------------------------------------------------------------------
void testSanitize ()
{
	CHECK (sanitizeUtf8 ("abc") == "abc");
	CHECK (sanitizeUtf8 ("分轨") == "分轨");
	CHECK (sanitizeUtf8 (std::string ("a\x80" "b")) == "a\xEF\xBF\xBD" "b");
	CHECK (sanitizeUtf8 (std::string ("\xC3\x28")) == "\xEF\xBF\xBD" "(");
	CHECK (sanitizeUtf8 (std::string ("\xF0\x9F\x8E\xB5")) == "\xF0\x9F\x8E\xB5");
	CHECK (isValidUtf8 (sanitizeUtf8 (std::string ("\xED\xA0\x80\x80"))));
}

} // namespace

//------------------------------------------------------------------------
int main ()
{
	testPrimitives ();
	testStructures ();
	testStrictRejects ();
	testDepthLimit ();
	testDuplicateKeys ();
	testStrings ();
	testSerialize ();
	testRoundTrip ();
	testSanitize ();

	std::printf ("stemdeck_json_test: %d checks, %d failed\n", g_total, g_failed);
	return g_failed == 0 ? 0 : 1;
}
