//-----------------------------------------------------------------------------
// StemDeck VST3 壳——严格 JSON（RFC 8259）取值、解析与序列化。纯 C++，不引 SDK。
//
// 为什么自己写：
//   * SDK 里带的 sheredom json.h／jsoncxx.h 只能解析，而且偏 JSON5（允许注释、
//     单引号、尾逗号）——服务端发的是严格 JSON，宽松解析会把「服务端发了我们不认识的
//     东西」悄悄咽下去；
//   * 我们还要往服务端发请求，SDK 那份没有序列化。
//
// 口径（与 Python 端 json 对齐的地方）：
//   * 字符串按 UTF-8 原样收发（服务端 json.dumps(ensure_ascii=False)），控制字符转义；
//   * 重复的成员名：后出现的覆盖先出现的（json.loads 的行为），位置保持第一次出现处；
//   * 数字只认 -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?，NaN／Infinity 一律拒绝；
//   * 解析失败的输入整块拒绝，不做「读多少算多少」。
//-----------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace StemDeck {

class JsonValue;
struct JsonMember; // 定义在 JsonValue 之后：成员里要按值放一个 JsonValue

class JsonValue
{
public:
	enum class Type
	{
		Null,
		Bool,
		Number,
		String,
		Array,
		Object
	};

	JsonValue ();
	JsonValue (const JsonValue&);
	JsonValue (JsonValue&&) noexcept;
	JsonValue& operator= (const JsonValue&);
	JsonValue& operator= (JsonValue&&) noexcept;
	~JsonValue ();

	static JsonValue makeBool (bool value);
	static JsonValue makeNumber (double value);
	static JsonValue makeInt (std::int64_t value);
	static JsonValue makeString (std::string value);
	static JsonValue makeArray (std::vector<JsonValue> items = {});
	static JsonValue makeObject (std::vector<JsonMember> members = {});

	Type type () const { return type_; }
	bool isNull () const { return type_ == Type::Null; }
	bool isBool () const { return type_ == Type::Bool; }
	bool isNumber () const { return type_ == Type::Number; }
	bool isString () const { return type_ == Type::String; }
	bool isArray () const { return type_ == Type::Array; }
	bool isObject () const { return type_ == Type::Object; }

	// 取值：类型不对时返回 fallback，绝不抛异常——解析结果里的类型本来就不可信。
	bool asBool (bool fallback = false) const;
	double asNumber (double fallback = 0.0) const;
	std::int64_t asInt (std::int64_t fallback = 0) const;
	const std::string& asString () const; // 非字符串时是空串
	const std::vector<JsonValue>& items () const;
	const std::vector<JsonMember>& members () const;

	// 对象成员查找；没有返回 nullptr。
	const JsonValue* find (std::string_view key) const;

	// 便捷取值（对象成员；缺失或类型不对时给 fallback）。
	std::string stringOr (std::string_view key, std::string fallback = {}) const;
	double numberOr (std::string_view key, double fallback = 0.0) const;
	std::int64_t intOr (std::string_view key, std::int64_t fallback = 0) const;
	bool boolOr (std::string_view key, bool fallback = false) const;

	// 构造：往对象里加成员（同名覆盖、保持原位置），往数组里追加元素。
	JsonValue& set (std::string key, JsonValue value);
	JsonValue& push (JsonValue value);

private:
	Type type_ {Type::Null};
	bool bool_ {false};
	double number_ {0.0};
	std::string string_;
	std::vector<JsonValue> items_;
	std::vector<JsonMember> members_;
};

// 对象成员。必须定义在 JsonValue 之后（按值放一个 JsonValue），
// 所以 JsonValue 里只能持有 std::vector<JsonMember>（C++17 允许不完整类型的 vector）。
struct JsonMember
{
	std::string key;
	JsonValue value;
};

// 嵌套深度上限：服务端的消息不会有这么深，防止损坏／恶意的输入把栈打爆。
constexpr int kJsonMaxDepth = 64;

// 严格解析。成功返回 true 并填 out；失败返回 false，error 里给「偏移 + 原因」。
bool parseJson (std::string_view text, JsonValue& out, std::string& error);

// 序列化并追加到 out（不追加换行，由调用方决定行协议）。
void serializeJson (const JsonValue& value, std::string& out);

// 序列化成一行（不含换行）。
std::string toJsonString (const JsonValue& value);

} // namespace StemDeck
