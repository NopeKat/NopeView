// ④-1：自写 JSON 解析器与生成器（#0563 不引第三方、不建 third_party）。
// 只负责"文本 ↔ 值树"两件事，不认识任何业务键：settings.json 与将来的
// plugins.json 共用同一份。
// 严格按 RFC 8259：对象、数组、字符串（含转义与 \uXXXX 代理对）、数字
//（负号/小数/指数）、true/false/null、任意嵌套、标准空白全都支持；
// 语法不符就是失败，不做错误恢复（#0634：坏文件整份作废）。
// 版式固定（#0635）：2 空格缩进、CRLF 行尾、末尾一个换行——全项目只有一种写法，
// 因此 Serialize 不再提供参数。
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace NopeView::Json
{
enum class Type
{
    Null,
    Bool,
    Number,
    String,
    Object,
    Array,
};

// 值树节点。对象的成员按键插入顺序保存，因此"读进来再写回去"能保持原样，
// 程序不认识的键也不会被打乱位置（#0636）。
class Value
{
public:
    // 一个对象成员。声明在类外、定义在 Value 之后：它要按值持有 Value，
    // 只能在 Value 完整之后才能定义（std::vector 允许不完整元素类型）。
    struct Member;

    Value() = default;  // Null
    explicit Value(bool value);
    explicit Value(double value);
    explicit Value(std::string value);

    static Value MakeObject();
    static Value MakeArray();

    Type GetType() const { return m_type; }

    // 对象：找不到返回 nullptr。两套重载对应"看"与"就地改"，
    // 后者用于在保留父对象其它键的前提下只动自己管的成员（#0636）。
    const Value* Find(std::string_view key) const;
    Value* Find(std::string_view key);

    // 对象：写入成员。已存在则原地覆盖（键位不变），不存在则追加到末尾。
    // 自身不是对象时先转成空对象，避免调用方到处判类型。
    Value& Set(std::string_view key, Value value);

    // 数组：追加、计数。
    void Append(Value value);
    std::size_t Count() const { return m_elements.size(); }

    // 标量。调用方必须先确认 GetType，类型不符时返回值无意义（不做隐式转换）。
    bool AsBool() const { return m_bool; }
    double AsNumber() const { return m_number; }
    const std::string& AsString() const { return m_string; }

    // 数组元素 / 对象成员，均按原始顺序。
    const std::vector<Value>& Elements() const { return m_elements; }
    const std::vector<Member>& Members() const { return m_members; }

private:
    Type m_type = Type::Null;
    bool m_bool = false;
    double m_number = 0.0;
    std::string m_string;               // String 的正文 / Object 成员值是字符串时同一字段
    std::vector<Value> m_elements;      // Array
    std::vector<Member> m_members;      // Object
};

struct Value::Member
{
    std::string m_key;
    Value m_value;
};

// 解析整份文本。成功返回 true 且 out 是完整树；任何语法问题返回 false，
// 此时 out 的内容没有意义。空文本、只含空白、尾部有多余内容都算失败。
// 接受开头 3 字节的 UTF-8 BOM（#0637：写不加、读容忍）。
bool Parse(std::string_view text, Value& out);

// 生成文本。版式固定，永远以 CRLF 结尾。
std::string Serialize(const Value& value);
}  // namespace NopeView::Json
