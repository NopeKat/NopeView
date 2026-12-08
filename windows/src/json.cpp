// ④-1：JSON 解析器与生成器的实现。递归下降，严格按 RFC 8259。
// 不做错误恢复：解析到一半发现语法问题就整份失败（#0634 的"整份作废"由此落地）。
#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace NopeView::Json
{
namespace
{
// 嵌套深度上限：settings.json 只有两层，但解析器是通用工具，
// 给一个上限避免恶意/损坏文件把栈打穿。
constexpr int kMaxDepth = 64;
// 单个文件读取上限由调用方把关；这里只限制数字/字符串不无限增长。

bool IsWhitespace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool IsDigit(char c)
{
    return c >= '0' && c <= '9';
}

// 返回十六进制数字的值，非法字符返回 -1。
int HexValue(char c)
{
    if (c >= '0' && c <= '9')
    {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f')
    {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F')
    {
        return c - 'A' + 10;
    }
    return -1;
}

// 码位 → UTF-8 字节。字符串在内存里始终是 UTF-8，与磁盘编码一致，
// 因此"读出来再写回去"不需要任何转码。
void AppendUtf8(unsigned codePoint, std::string& out)
{
    if (codePoint < 0x80)
    {
        out.push_back(static_cast<char>(codePoint));
    }
    else if (codePoint < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
    else if (codePoint < 0x10000)
    {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

class Parser
{
public:
    explicit Parser(std::string_view text) : m_text(text) {}

    bool ParseDocument(Value& out)
    {
        SkipWhitespace();
        if (!ParseValue(out, 0))
        {
            return false;
        }
        SkipWhitespace();
        return m_pos == m_text.size();
    }

private:
    // 深度只对容器累加：标量不进递归。
    bool ParseValue(Value& out, int depth)
    {
        if (depth > kMaxDepth || m_pos >= m_text.size())
        {
            return false;
        }
        switch (m_text[m_pos])
        {
        case '{':
            return ParseObject(out, depth);
        case '[':
            return ParseArray(out, depth);
        case '"':
        {
            std::string text;
            if (!ParseString(text))
            {
                return false;
            }
            out = Value(std::move(text));
            return true;
        }
        case 't':
            if (!ConsumeLiteral("true"))
            {
                return false;
            }
            out = Value(true);
            return true;
        case 'f':
            if (!ConsumeLiteral("false"))
            {
                return false;
            }
            out = Value(false);
            return true;
        case 'n':
            if (!ConsumeLiteral("null"))
            {
                return false;
            }
            out = Value();
            return true;
        default:
            return ParseNumber(out);
        }
    }

    bool ParseObject(Value& out, int depth)
    {
        ++m_pos;  // '{'
        out = Value::MakeObject();
        SkipWhitespace();
        if (m_pos < m_text.size() && m_text[m_pos] == '}')
        {
            ++m_pos;
            return true;
        }
        for (;;)
        {
            SkipWhitespace();
            if (m_pos >= m_text.size() || m_text[m_pos] != '"')
            {
                return false;
            }
            std::string key;
            if (!ParseString(key))
            {
                return false;
            }
            SkipWhitespace();
            if (m_pos >= m_text.size() || m_text[m_pos] != ':')
            {
                return false;
            }
            ++m_pos;
            SkipWhitespace();
            Value member;
            if (!ParseValue(member, depth + 1))
            {
                return false;
            }
            out.Set(key, std::move(member));
            SkipWhitespace();
            if (m_pos >= m_text.size())
            {
                return false;
            }
            if (m_text[m_pos] == ',')
            {
                ++m_pos;
                continue;
            }
            if (m_text[m_pos] == '}')
            {
                ++m_pos;
                return true;
            }
            return false;
        }
    }

    bool ParseArray(Value& out, int depth)
    {
        ++m_pos;  // '['
        out = Value::MakeArray();
        SkipWhitespace();
        if (m_pos < m_text.size() && m_text[m_pos] == ']')
        {
            ++m_pos;
            return true;
        }
        for (;;)
        {
            SkipWhitespace();
            Value element;
            if (!ParseValue(element, depth + 1))
            {
                return false;
            }
            out.Append(std::move(element));
            SkipWhitespace();
            if (m_pos >= m_text.size())
            {
                return false;
            }
            if (m_text[m_pos] == ',')
            {
                ++m_pos;
                continue;
            }
            if (m_text[m_pos] == ']')
            {
                ++m_pos;
                return true;
            }
            return false;
        }
    }

    bool ParseString(std::string& out)
    {
        if (m_pos >= m_text.size() || m_text[m_pos] != '"')
        {
            return false;
        }
        ++m_pos;
        out.clear();
        while (m_pos < m_text.size())
        {
            const unsigned char c = static_cast<unsigned char>(m_text[m_pos]);
            if (c == '"')
            {
                ++m_pos;
                return true;
            }
            // 未转义的控制字符在 JSON 里非法（必须写成 \u00XX）。
            if (c < 0x20)
            {
                return false;
            }
            if (c != '\\')
            {
                out.push_back(static_cast<char>(c));
                ++m_pos;
                continue;
            }
            ++m_pos;  // 吃掉反斜杠
            if (m_pos >= m_text.size())
            {
                return false;
            }
            const char escape = m_text[m_pos++];
            switch (escape)
            {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u':
            {
                unsigned codePoint = 0;
                if (!ParseHex4(codePoint))
                {
                    return false;
                }
                if (codePoint >= 0xD800 && codePoint <= 0xDBFF)
                {
                    // 高代理项必须紧跟 \uDC00-\uDFFF，否则是孤立代理项。
                    if (m_pos + 1 >= m_text.size() || m_text[m_pos] != '\\' ||
                        m_text[m_pos + 1] != 'u')
                    {
                        return false;
                    }
                    m_pos += 2;
                    unsigned low = 0;
                    if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF)
                    {
                        return false;
                    }
                    codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                }
                else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF)
                {
                    return false;  // 孤立低代理项
                }
                AppendUtf8(codePoint, out);
                break;
            }
            default:
                return false;
            }
        }
        return false;  // 到结尾都没等到收尾引号
    }

    bool ParseHex4(unsigned& out)
    {
        if (m_pos + 4 > m_text.size())
        {
            return false;
        }
        unsigned value = 0;
        for (int i = 0; i < 4; ++i)
        {
            const int digit = HexValue(m_text[m_pos + static_cast<std::size_t>(i)]);
            if (digit < 0)
            {
                return false;
            }
            value = (value << 4) | static_cast<unsigned>(digit);
        }
        m_pos += 4;
        out = value;
        return true;
    }

    // 严格按 JSON 数字文法扫描：-? (0 | [1-9][0-9]*) (. [0-9]+)? ([eE] [+-]? [0-9]+)?
    // 不接受前导 0（01）、前导 +、单独的小数点（.5 / 1.）、Infinity、NaN。
    bool ParseNumber(Value& out)
    {
        const std::size_t start = m_pos;
        if (m_text[m_pos] == '-')
        {
            ++m_pos;
        }
        if (m_pos >= m_text.size())
        {
            return false;
        }
        if (m_text[m_pos] == '0')
        {
            ++m_pos;
        }
        else if (IsDigit(m_text[m_pos]))
        {
            while (m_pos < m_text.size() && IsDigit(m_text[m_pos]))
            {
                ++m_pos;
            }
        }
        else
        {
            return false;
        }
        if (m_pos < m_text.size() && m_text[m_pos] == '.')
        {
            ++m_pos;
            if (m_pos >= m_text.size() || !IsDigit(m_text[m_pos]))
            {
                return false;
            }
            while (m_pos < m_text.size() && IsDigit(m_text[m_pos]))
            {
                ++m_pos;
            }
        }
        if (m_pos < m_text.size() && (m_text[m_pos] == 'e' || m_text[m_pos] == 'E'))
        {
            ++m_pos;
            if (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
            {
                ++m_pos;
            }
            if (m_pos >= m_text.size() || !IsDigit(m_text[m_pos]))
            {
                return false;
            }
            while (m_pos < m_text.size() && IsDigit(m_text[m_pos]))
            {
                ++m_pos;
            }
        }
        // 文法已经保证是合法数字串，这里借 strtod 转值（程序不改 locale，小数点恒为 '.'）。
        const std::string token(m_text.substr(start, m_pos - start));
        const double number = std::strtod(token.c_str(), nullptr);
        if (!std::isfinite(number))
        {
            return false;  // 1e999 之类：值树只存 double，溢出就不认
        }
        out = Value(number);
        return true;
    }

    bool ConsumeLiteral(std::string_view literal)
    {
        if (m_text.size() - m_pos < literal.size() ||
            m_text.compare(m_pos, literal.size(), literal) != 0)
        {
            return false;
        }
        m_pos += literal.size();
        return true;
    }

    void SkipWhitespace()
    {
        while (m_pos < m_text.size() && IsWhitespace(m_text[m_pos]))
        {
            ++m_pos;
        }
    }

    std::string_view m_text;
    std::size_t m_pos = 0;
};

std::string FormatNumber(double value)
{
    // 整数按整数写（坐标、序号、版本号全是整数），避免 4294967296 变成 4.294967296e+09。
    if (value == std::floor(value) && std::fabs(value) < 9.007199254740992e15)
    {
        char buffer[32] = {};
        std::snprintf(buffer, sizeof(buffer), "%.0f", value);
        return buffer;
    }
    // 其余按 17 位有效数字输出——double 的往返打印下限，读回来仍是同一个值。
    char buffer[40] = {};
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

void WriteEscaped(std::string_view text, std::string& out)
{
    out.push_back('"');
    for (const char raw : text)
    {
        const unsigned char c = static_cast<unsigned char>(raw);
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
            if (c < 0x20)
            {
                char buffer[8] = {};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                out += buffer;
            }
            else
            {
                out.push_back(raw);  // UTF-8 字节原样输出，不转义非 ASCII
            }
            break;
        }
    }
    out.push_back('"');
}

void WriteIndent(int depth, std::string& out)
{
    out.append(static_cast<std::size_t>(depth) * 2, ' ');
}

void WriteValue(const Value& value, int depth, std::string& out)
{
    switch (value.GetType())
    {
    case Type::Null:
        out += "null";
        break;
    case Type::Bool:
        out += value.AsBool() ? "true" : "false";
        break;
    case Type::Number:
        out += FormatNumber(value.AsNumber());
        break;
    case Type::String:
        WriteEscaped(value.AsString(), out);
        break;
    case Type::Array:
    {
        const std::vector<Value>& elements = value.Elements();
        if (elements.empty())
        {
            out += "[]";
            break;
        }
        out += "[\r\n";
        for (std::size_t i = 0; i < elements.size(); ++i)
        {
            WriteIndent(depth + 1, out);
            WriteValue(elements[i], depth + 1, out);
            out += (i + 1 < elements.size()) ? ",\r\n" : "\r\n";
        }
        WriteIndent(depth, out);
        out += ']';
        break;
    }
    case Type::Object:
    {
        const std::vector<Value::Member>& members = value.Members();
        if (members.empty())
        {
            out += "{}";
            break;
        }
        out += "{\r\n";
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            WriteIndent(depth + 1, out);
            WriteEscaped(members[i].m_key, out);
            out += ": ";
            WriteValue(members[i].m_value, depth + 1, out);
            out += (i + 1 < members.size()) ? ",\r\n" : "\r\n";
        }
        WriteIndent(depth, out);
        out += '}';
        break;
    }
    }
}
}  // namespace

Value::Value(bool value) : m_type(Type::Bool), m_bool(value) {}

Value::Value(double value) : m_type(Type::Number), m_number(value) {}

Value::Value(std::string value) : m_type(Type::String), m_string(std::move(value)) {}

Value Value::MakeObject()
{
    Value object;
    object.m_type = Type::Object;
    return object;
}

Value Value::MakeArray()
{
    Value array;
    array.m_type = Type::Array;
    return array;
}

const Value* Value::Find(std::string_view key) const
{
    if (m_type != Type::Object)
    {
        return nullptr;
    }
    for (const Member& member : m_members)
    {
        if (member.m_key == key)
        {
            return &member.m_value;
        }
    }
    return nullptr;
}

Value* Value::Find(std::string_view key)
{
    return const_cast<Value*>(static_cast<const Value&>(*this).Find(key));
}

Value& Value::Set(std::string_view key, Value value)
{
    if (m_type != Type::Object)
    {
        *this = MakeObject();
    }
    for (Member& member : m_members)
    {
        if (member.m_key == key)
        {
            member.m_value = std::move(value);
            return member.m_value;
        }
    }
    m_members.push_back(Member{std::string(key), std::move(value)});
    return m_members.back().m_value;
}

void Value::Append(Value value)
{
    if (m_type != Type::Array)
    {
        *this = MakeArray();
    }
    m_elements.push_back(std::move(value));
}

bool Parse(std::string_view text, Value& out)
{
    // 读容忍 BOM（#0637）：写出去不带，但用户用记事本存一次就会多出来。
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
    {
        text.remove_prefix(3);
    }
    Parser parser(text);
    return parser.ParseDocument(out);
}

std::string Serialize(const Value& value)
{
    std::string text;
    WriteValue(value, 0, text);
    text += "\r\n";
    return text;
}
}  // namespace NopeView::Json
