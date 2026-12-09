//-----------------------------------------------------------------------------
// StemDeck VST3 壳——严格 JSON 实现。
//-----------------------------------------------------------------------------
#include "stemdeckjson.h"

#include "stemdecktext.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace StemDeck {

namespace {

const std::string kEmptyString;
const std::vector<JsonValue> kEmptyItems;
const std::vector<JsonMember> kEmptyMembers;

bool isDigit (char c)
{
	return c >= '0' && c <= '9';
}

void appendEscaped (std::string& out, std::string_view raw)
{
	// 来源不保证是合法 UTF-8（宿主给的路径、文件名可能带本地代码页字节）：
	// 先洗一遍，保证发出去的行能被服务端按 UTF-8 解开。
	const std::string text = isValidUtf8 (raw) ? std::string (raw) : sanitizeUtf8 (raw);

	out.push_back ('"');
	for (const char c : text)
	{
		const unsigned char u = static_cast<unsigned char> (c);
		switch (c)
		{
			case '"':
				out += "\\\"";
				break;
			case '\\':
				out += "\\\\";
				break;
			case '\b':
				out += "\\b";
				break;
			case '\f':
				out += "\\f";
				break;
			case '\n':
				out += "\\n";
				break;
			case '\r':
				out += "\\r";
				break;
			case '\t':
				out += "\\t";
				break;
			default:
				if (u < 0x20u)
				{
					char buf[8] = {};
					std::snprintf (buf, sizeof (buf), "\\u%04x", static_cast<unsigned> (u));
					out += buf;
				}
				else
				{
					out.push_back (c);
				}
				break;
		}
	}
	out.push_back ('"');
}

void appendNumber (std::string& out, double value)
{
	if (!std::isfinite (value))
	{
		out += "null"; // JSON 没有 NaN／Infinity；非有限值一律写 null，调用方自己看着办
		return;
	}
	if (value == std::floor (value) && std::fabs (value) <= 9007199254740992.0)
	{
		char buf[32] = {};
		const auto res = std::to_chars (buf, buf + sizeof (buf),
		                                static_cast<std::int64_t> (value));
		out.append (buf, res.ptr);
		return;
	}
	char buf[40] = {};
	const auto res = std::to_chars (buf, buf + sizeof (buf), value);
	if (res.ec != std::errc ())
	{
		out += "null";
		return;
	}
	out.append (buf, res.ptr);
}

class Parser
{
public:
	Parser (std::string_view text) : text_ (text) {}

	bool parseDocument (JsonValue& out, std::string& error)
	{
		// 整段先验 UTF-8：字符串里我们是按字节原样搬的，不验就会把坏字节带进内存。
		if (!isValidUtf8 (text_))
		{
			error = "输入不是合法 UTF-8";
			return false;
		}
		skipWhitespace ();
		JsonValue value;
		if (!parseValue (value, 0))
		{
			error = error_;
			return false;
		}
		skipWhitespace ();
		if (pos_ != text_.size ())
		{
			fail ("多余内容（JSON 后面还有字符）");
			error = error_;
			return false;
		}
		out = std::move (value);
		return true;
	}

private:
	void fail (const char* what)
	{
		if (error_.empty ())
			error_ = std::string (what) + "（偏移 " + std::to_string (pos_) + "）";
	}

	void skipWhitespace ()
	{
		while (pos_ < text_.size ())
		{
			const char c = text_[pos_];
			if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
				++pos_;
			else
				break;
		}
	}

	bool literal (std::string_view word)
	{
		if (text_.substr (pos_, word.size ()) != word)
			return false;
		pos_ += word.size ();
		return true;
	}

	bool parseValue (JsonValue& out, int depth)
	{
		if (depth > kJsonMaxDepth)
		{
			fail ("嵌套超过上限");
			return false;
		}
		if (pos_ >= text_.size ())
		{
			fail ("内容意外结束");
			return false;
		}

		const char c = text_[pos_];
		switch (c)
		{
			case '{':
				return parseObject (out, depth);
			case '[':
				return parseArray (out, depth);
			case '"':
			{
				std::string s;
				if (!parseString (s))
					return false;
				out = JsonValue::makeString (std::move (s));
				return true;
			}
			case 't':
				if (!literal ("true"))
				{
					fail ("不是合法字面量");
					return false;
				}
				out = JsonValue::makeBool (true);
				return true;
			case 'f':
				if (!literal ("false"))
				{
					fail ("不是合法字面量");
					return false;
				}
				out = JsonValue::makeBool (false);
				return true;
			case 'n':
				if (!literal ("null"))
				{
					fail ("不是合法字面量");
					return false;
				}
				out = JsonValue ();
				return true;
			default:
				if (c == '-' || isDigit (c))
					return parseNumber (out);
				fail ("意外的字符");
				return false;
		}
	}

	bool parseObject (JsonValue& out, int depth)
	{
		++pos_; // '{'
		JsonValue object = JsonValue::makeObject ();
		skipWhitespace ();
		if (pos_ < text_.size () && text_[pos_] == '}')
		{
			++pos_;
			out = std::move (object);
			return true;
		}
		for (;;)
		{
			skipWhitespace ();
			if (pos_ >= text_.size () || text_[pos_] != '"')
			{
				fail ("对象成员名必须是字符串");
				return false;
			}
			std::string key;
			if (!parseString (key))
				return false;
			skipWhitespace ();
			if (pos_ >= text_.size () || text_[pos_] != ':')
			{
				fail ("成员名后面缺冒号");
				return false;
			}
			++pos_;
			skipWhitespace ();
			JsonValue value;
			if (!parseValue (value, depth + 1))
				return false;
			object.set (std::move (key), std::move (value));
			skipWhitespace ();
			if (pos_ >= text_.size ())
			{
				fail ("对象没有结束");
				return false;
			}
			if (text_[pos_] == ',')
			{
				++pos_;
				continue;
			}
			if (text_[pos_] == '}')
			{
				++pos_;
				out = std::move (object);
				return true;
			}
			fail ("对象成员之间只能是逗号或右花括号");
			return false;
		}
	}

	bool parseArray (JsonValue& out, int depth)
	{
		++pos_; // '['
		JsonValue array = JsonValue::makeArray ();
		skipWhitespace ();
		if (pos_ < text_.size () && text_[pos_] == ']')
		{
			++pos_;
			out = std::move (array);
			return true;
		}
		for (;;)
		{
			skipWhitespace ();
			JsonValue value;
			if (!parseValue (value, depth + 1))
				return false;
			array.push (std::move (value));
			skipWhitespace ();
			if (pos_ >= text_.size ())
			{
				fail ("数组没有结束");
				return false;
			}
			if (text_[pos_] == ',')
			{
				++pos_;
				continue;
			}
			if (text_[pos_] == ']')
			{
				++pos_;
				out = std::move (array);
				return true;
			}
			fail ("数组元素之间只能是逗号或右方括号");
			return false;
		}
	}

	bool parseHex4 (uint32_t& out)
	{
		if (text_.size () - pos_ < 4)
		{
			fail ("\\u 转义不完整");
			return false;
		}
		uint32_t value = 0;
		for (int i = 0; i < 4; ++i)
		{
			const char c = text_[pos_ + static_cast<size_t> (i)];
			uint32_t digit = 0;
			if (c >= '0' && c <= '9')
				digit = static_cast<uint32_t> (c - '0');
			else if (c >= 'a' && c <= 'f')
				digit = static_cast<uint32_t> (c - 'a') + 10u;
			else if (c >= 'A' && c <= 'F')
				digit = static_cast<uint32_t> (c - 'A') + 10u;
			else
			{
				fail ("\\u 转义里不是十六进制");
				return false;
			}
			value = (value << 4) | digit;
		}
		pos_ += 4;
		out = value;
		return true;
	}

	bool parseString (std::string& out)
	{
		++pos_; // 开头的引号
		out.clear ();
		for (;;)
		{
			if (pos_ >= text_.size ())
			{
				fail ("字符串没有结束");
				return false;
			}
			const char c = text_[pos_];
			if (c == '"')
			{
				++pos_;
				return true;
			}
			if (static_cast<unsigned char> (c) < 0x20u)
			{
				fail ("字符串里有未转义的控制字符");
				return false;
			}
			if (c != '\\')
			{
				out.push_back (c);
				++pos_;
				continue;
			}

			++pos_;
			if (pos_ >= text_.size ())
			{
				fail ("转义没有结束");
				return false;
			}
			const char esc = text_[pos_++];
			switch (esc)
			{
				case '"':
					out.push_back ('"');
					break;
				case '\\':
					out.push_back ('\\');
					break;
				case '/':
					out.push_back ('/');
					break;
				case 'b':
					out.push_back ('\b');
					break;
				case 'f':
					out.push_back ('\f');
					break;
				case 'n':
					out.push_back ('\n');
					break;
				case 'r':
					out.push_back ('\r');
					break;
				case 't':
					out.push_back ('\t');
					break;
				case 'u':
				{
					uint32_t cp = 0;
					if (!parseHex4 (cp))
						return false;
					if (cp >= 0xD800u && cp <= 0xDBFFu)
					{
						// 高代理后面必须跟低代理，否则是半个字符。
						if (text_.size () - pos_ < 2 || text_[pos_] != '\\' || text_[pos_ + 1] != 'u')
						{
							fail ("孤立的高代理转义");
							return false;
						}
						pos_ += 2;
						uint32_t low = 0;
						if (!parseHex4 (low))
							return false;
						if (low < 0xDC00u || low > 0xDFFFu)
						{
							fail ("高代理后面不是低代理");
							return false;
						}
						cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
					}
					else if (cp >= 0xDC00u && cp <= 0xDFFFu)
					{
						fail ("孤立的低代理转义");
						return false;
					}
					appendUtf8 (out, cp);
					break;
				}
				default:
					fail ("未知的转义");
					return false;
			}
		}
	}

	bool parseNumber (JsonValue& out)
	{
		const size_t start = pos_;
		if (text_[pos_] == '-')
			++pos_;
		if (pos_ >= text_.size ())
		{
			fail ("数字不完整");
			return false;
		}
		if (text_[pos_] == '0')
		{
			++pos_;
		}
		else if (isDigit (text_[pos_]))
		{
			while (pos_ < text_.size () && isDigit (text_[pos_]))
				++pos_;
		}
		else
		{
			fail ("数字不合法");
			return false;
		}
		if (pos_ < text_.size () && text_[pos_] == '.')
		{
			++pos_;
			if (pos_ >= text_.size () || !isDigit (text_[pos_]))
			{
				fail ("小数点后面缺数字");
				return false;
			}
			while (pos_ < text_.size () && isDigit (text_[pos_]))
				++pos_;
		}
		if (pos_ < text_.size () && (text_[pos_] == 'e' || text_[pos_] == 'E'))
		{
			++pos_;
			if (pos_ < text_.size () && (text_[pos_] == '+' || text_[pos_] == '-'))
				++pos_;
			if (pos_ >= text_.size () || !isDigit (text_[pos_]))
			{
				fail ("指数部分缺数字");
				return false;
			}
			while (pos_ < text_.size () && isDigit (text_[pos_]))
				++pos_;
		}

		const std::string_view token = text_.substr (start, pos_ - start);
		double value = 0.0;
		const auto res = std::from_chars (token.data (), token.data () + token.size (), value);
		if (res.ec != std::errc () || res.ptr != token.data () + token.size ())
		{
			// 语法已经过了，转换失败只可能是溢出（例如 1e999）。按 JSON 语义取无穷大不行，
			// 这里显式拒绝：宁可报错也不把一个假数字发给服务端。
			fail ("数字超出可表示范围");
			return false;
		}
		out = JsonValue::makeNumber (value);
		return true;
	}

	std::string_view text_;
	size_t pos_ {0};
	std::string error_;
};

void serializeInto (const JsonValue& value, std::string& out)
{
	switch (value.type ())
	{
		case JsonValue::Type::Null:
			out += "null";
			break;
		case JsonValue::Type::Bool:
			out += value.asBool () ? "true" : "false";
			break;
		case JsonValue::Type::Number:
			appendNumber (out, value.asNumber ());
			break;
		case JsonValue::Type::String:
			appendEscaped (out, value.asString ());
			break;
		case JsonValue::Type::Array:
		{
			out.push_back ('[');
			bool first = true;
			for (const JsonValue& item : value.items ())
			{
				if (!first)
					out.push_back (',');
				first = false;
				serializeInto (item, out);
			}
			out.push_back (']');
			break;
		}
		case JsonValue::Type::Object:
		{
			out.push_back ('{');
			bool first = true;
			for (const JsonMember& member : value.members ())
			{
				if (!first)
					out.push_back (',');
				first = false;
				appendEscaped (out, member.key);
				out.push_back (':');
				serializeInto (member.value, out);
			}
			out.push_back ('}');
			break;
		}
	}
}

} // namespace

//------------------------------------------------------------------------
JsonValue::JsonValue () = default;
JsonValue::JsonValue (const JsonValue&) = default;
JsonValue::JsonValue (JsonValue&&) noexcept = default;
JsonValue& JsonValue::operator= (const JsonValue&) = default;
JsonValue& JsonValue::operator= (JsonValue&&) noexcept = default;
JsonValue::~JsonValue () = default;

//------------------------------------------------------------------------
JsonValue JsonValue::makeBool (bool value)
{
	JsonValue v;
	v.type_ = Type::Bool;
	v.bool_ = value;
	return v;
}

JsonValue JsonValue::makeNumber (double value)
{
	JsonValue v;
	v.type_ = Type::Number;
	v.number_ = value;
	return v;
}

JsonValue JsonValue::makeInt (std::int64_t value)
{
	return makeNumber (static_cast<double> (value));
}

JsonValue JsonValue::makeString (std::string value)
{
	JsonValue v;
	v.type_ = Type::String;
	v.string_ = std::move (value);
	return v;
}

JsonValue JsonValue::makeArray (std::vector<JsonValue> items)
{
	JsonValue v;
	v.type_ = Type::Array;
	v.items_ = std::move (items);
	return v;
}

JsonValue JsonValue::makeObject (std::vector<JsonMember> members)
{
	JsonValue v;
	v.type_ = Type::Object;
	v.members_ = std::move (members);
	return v;
}

//------------------------------------------------------------------------
bool JsonValue::asBool (bool fallback) const
{
	return type_ == Type::Bool ? bool_ : fallback;
}

double JsonValue::asNumber (double fallback) const
{
	return type_ == Type::Number ? number_ : fallback;
}

std::int64_t JsonValue::asInt (std::int64_t fallback) const
{
	if (type_ != Type::Number)
		return fallback;
	if (!std::isfinite (number_))
		return fallback;
	if (number_ >= 9223372036854775807.0)
		return std::numeric_limits<std::int64_t>::max ();
	if (number_ <= -9223372036854775808.0)
		return std::numeric_limits<std::int64_t>::min ();
	return static_cast<std::int64_t> (number_);
}

const std::string& JsonValue::asString () const
{
	return type_ == Type::String ? string_ : kEmptyString;
}

const std::vector<JsonValue>& JsonValue::items () const
{
	return type_ == Type::Array ? items_ : kEmptyItems;
}

const std::vector<JsonMember>& JsonValue::members () const
{
	return type_ == Type::Object ? members_ : kEmptyMembers;
}

//------------------------------------------------------------------------
const JsonValue* JsonValue::find (std::string_view key) const
{
	if (type_ != Type::Object)
		return nullptr;
	for (const JsonMember& member : members_)
	{
		if (member.key == key)
			return &member.value;
	}
	return nullptr;
}

std::string JsonValue::stringOr (std::string_view key, std::string fallback) const
{
	const JsonValue* v = find (key);
	if (!v || !v->isString ())
		return fallback;
	return v->asString ();
}

double JsonValue::numberOr (std::string_view key, double fallback) const
{
	const JsonValue* v = find (key);
	if (!v || !v->isNumber ())
		return fallback;
	return v->asNumber ();
}

std::int64_t JsonValue::intOr (std::string_view key, std::int64_t fallback) const
{
	const JsonValue* v = find (key);
	if (!v || !v->isNumber ())
		return fallback;
	return v->asInt (fallback);
}

bool JsonValue::boolOr (std::string_view key, bool fallback) const
{
	const JsonValue* v = find (key);
	if (!v || !v->isBool ())
		return fallback;
	return v->asBool ();
}

//------------------------------------------------------------------------
JsonValue& JsonValue::set (std::string key, JsonValue value)
{
	if (type_ != Type::Object)
	{
		// 拿非对象来 set 是调用方的错；这里转成对象而不是静默丢弃，
		// 免得构造请求时少一个字段却看不出来。
		*this = makeObject ();
	}
	for (JsonMember& member : members_)
	{
		if (member.key == key)
		{
			member.value = std::move (value);
			return *this;
		}
	}
	JsonMember member;
	member.key = std::move (key);
	member.value = std::move (value);
	members_.push_back (std::move (member));
	return *this;
}

JsonValue& JsonValue::push (JsonValue value)
{
	if (type_ != Type::Array)
		*this = makeArray ();
	items_.push_back (std::move (value));
	return *this;
}

//------------------------------------------------------------------------
bool parseJson (std::string_view text, JsonValue& out, std::string& error)
{
	error.clear ();
	Parser parser (text);
	return parser.parseDocument (out, error);
}

//------------------------------------------------------------------------
void serializeJson (const JsonValue& value, std::string& out)
{
	serializeInto (value, out);
}

//------------------------------------------------------------------------
std::string toJsonString (const JsonValue& value)
{
	std::string out;
	serializeJson (value, out);
	return out;
}

} // namespace StemDeck
