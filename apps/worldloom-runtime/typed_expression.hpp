#pragma once
#include <worldloom/sdk/v1/scalar.hpp>

namespace worldloom::apps::computation::typed {
// Contract samples can be entered as rounded decimal values. World predicates
// below always use exact equality, including at transition boundaries.
inline bool Matches(const Scalar& actual, const Scalar& expected) {
    if (!actual.IsNumeric() || !expected.IsNumeric()) return actual == expected;
    auto a = Real(actual);
    const auto b = Real(expected);
    if (std::trunc(a) == a || std::trunc(b) == b) return a == b;
    for (int i = 0; i < 4 && a != b; ++i) a = std::nextafter(a, b);
    return a == b;
}

inline bool Binary(std::string_view op, const Scalar& left, const Scalar& right,
                   Scalar& out, std::string& error) {
    if (op == "==" || op == "!=") {
        const bool numbers = left.IsNumeric() && right.IsNumeric();
        if (!numbers && left.Kind() != right.Kind()) return Fail(error, "相等比较需要同类值");
        const bool equal = numbers ? Real(left) == Real(right) : left == right;
        out = Scalar(op == "==" ? equal : !equal);
        return true;
    }
    if (op == "+") {
        if (const auto* a = std::get_if<std::string>(&left.StorageValue())) {
            const auto* b = std::get_if<std::string>(&right.StorageValue());
            if (!b) return Fail(error, "文本只能和文本拼接");
            out = Scalar(*a + *b);
            return Valid(out) || Fail(error, "拼接文本超过 1024 字");
        }
    }
    if (!left.IsNumeric() || !right.IsNumeric()) return Fail(error, "运算符 " + std::string(op) + " 需要数值");
    const auto a = Real(left), b = Real(right);
    if (op == "<") out = Scalar(a < b);
    else if (op == "<=") out = Scalar(a <= b);
    else if (op == ">") out = Scalar(a > b);
    else if (op == ">=") out = Scalar(a >= b);
    else if (op == "/") {
        if (b == 0) return Fail(error, "除数不能为零");
        out = Scalar(a / b);
    } else if (op == "%" || (std::holds_alternative<i64>(left.StorageValue()) &&
                            std::holds_alternative<i64>(right.StorageValue()))) {
        i64 x{}, y{};
        if (!Integer(left, x) || !Integer(right, y)) return Fail(error, "求余需要整数");
        if (op == "%") {
            if (!y) return Fail(error, "求余的除数不能为零");
            out = Scalar(x % y);
        } else if (op == "*") {
            if (x && std::abs(y) > exact / std::abs(x)) return Fail(error, "整数乘积超出精确范围");
            out = Scalar(x * y);
        } else out = Scalar(op == "+" ? x + y : x - y);
    } else if (op == "*") out = Scalar(a * b);
    else out = Scalar(op == "+" ? a + b : a - b);
    return Valid(out) || Fail(error, "计算结果超出有限数值范围");
}

// Parse once per model. The closed expression tree has no calls, assignments,
// object access or jumps. Lazy branches evaluate only their selected subtree.
class Expression {
public:
    static std::size_t Arity(std::string_view name) {
        if (name=="clamp" || name=="mix") return 3;
        if (name=="min" || name=="max" || name=="atan2" || name=="pow" || name=="hypot") return 2;
        if (name=="abs" || name=="sign" || name=="sqrt" || name=="sin" || name=="cos" ||
            name=="tan" || name=="asin" || name=="acos" || name=="atan" || name=="exp" ||
            name=="log" || name=="floor" || name=="ceil" || name=="round") return 1;
        return 0;
    }

    static bool Apply(std::string_view name,const std::array<f64,3>& args,Scalar& out,std::string& error) {
        const auto [x,y,z]=args;
        f64 result{};
        if (name=="abs") result=std::abs(x);
        else if (name=="sign") result=(x>0)-(x<0);
        else if (name=="sqrt") result=std::sqrt(x);
        else if (name=="sin") result=std::sin(x);
        else if (name=="cos") result=std::cos(x);
        else if (name=="tan") result=std::tan(x);
        else if (name=="asin") result=std::asin(x);
        else if (name=="acos") result=std::acos(x);
        else if (name=="atan") result=std::atan(x);
        else if (name=="exp") result=std::exp(x);
        else if (name=="log") result=std::log(x);
        else if (name=="floor") result=std::floor(x);
        else if (name=="ceil") result=std::ceil(x);
        else if (name=="round") result=std::round(x);
        else if (name=="min") result=(std::min)(x,y);
        else if (name=="max") result=(std::max)(x,y);
        else if (name=="atan2") result=std::atan2(x,y);
        else if (name=="pow") result=std::pow(x,y);
        else if (name=="hypot") result=std::hypot(x,y);
        else if (name=="mix") result=std::lerp(x,y,z);
        else if (name=="clamp") {
            if (y>z) return Fail(error,"clamp 下限不能高于上限");
            result=std::clamp(x,y,z);
        } else return Fail(error,"未定义函数 "+std::string(name));
        out=Scalar(result);
        return Valid(out) || Fail(error,"函数 "+std::string(name)+" 的参数或结果越界");
    }

    static bool Unary(std::string_view op,const Scalar& arg,Scalar& out,std::string& error) {
        if (op=="!") {
            const auto* flag=std::get_if<bool>(&arg.StorageValue());
            if (!flag) return Fail(error,"条件和逻辑运算需要布尔值");
            out=Scalar(!*flag);
        } else if (!arg.IsNumeric()) return Fail(error,"正负号需要数值");
        else if (op=="+") out=arg;
        else if (const auto* i=std::get_if<i64>(&arg.StorageValue())) out=Scalar(-*i);
        else out=Scalar(-Real(arg));
        return true;
    }

private:
    struct Node {
        std::string op;
        std::size_t first{}, second{}, third{};
        Scalar literal{};
    };
    std::vector<Node> nodes_;

    class Parser {
        std::string_view source_, token_;
        std::size_t cursor_{}, count_{};
        const std::map<std::string, std::size_t>& slots_;
        std::vector<Node>& nodes_;
        std::string& error_;

        bool Error(std::string message) {
            return Fail(error_, "表达式第 " + std::to_string(cursor_ - token_.size() + 1) + " 字节附近" + message);
        }

        bool Next() {
            token_ = {};
            const auto begin = source_.find_first_not_of(" \t\r\n", cursor_);
            if (begin == source_.npos) {
                cursor_ = source_.size();
                return true;
            }
            cursor_ = begin;
            if (++count_ > 256) return Error("超过 256 个词元");
            const char c = source_[cursor_++];
            const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
            const auto letter = [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
            };
            if (c == '"') {
                bool closed = false;
                while (cursor_ < source_.size()) {
                    const char ch = source_[cursor_++];
                    if (ch == '"') { closed = true; break; }
                    if (ch == '\\' && cursor_ < source_.size()) ++cursor_;
                }
                if (!closed) return Error("文本缺少结束引号");
            } else if (letter(c)) {
                while (cursor_ < source_.size() && (letter(source_[cursor_]) || digit(source_[cursor_]))) ++cursor_;
            } else if (digit(c)) {
                while (cursor_ < source_.size()) {
                    const char ch = source_[cursor_];
                    if (digit(ch) || ch == '.') ++cursor_;
                    else if (ch == 'e' || ch == 'E') {
                        ++cursor_;
                        if (cursor_ < source_.size() && (source_[cursor_] == '-' || source_[cursor_] == '+')) ++cursor_;
                    } else break;
                }
            } else {
                const auto pair = source_.substr(begin, 2);
                if (pair == "<=" || pair == ">=" || pair == "==" || pair == "!=" || pair == "&&" || pair == "||")
                    ++cursor_;
                else if (std::string_view("(),+-*/%!<>?:").find(c) == std::string_view::npos)
                    return Error("有不支持的符号");
            }
            token_ = source_.substr(begin, cursor_ - begin);
            return true;
        }

        static int Precedence(std::string_view op) {
            if (op == "?") return 1;
            if (op == "||") return 2;
            if (op == "&&") return 3;
            if (op == "==" || op == "!=") return 4;
            if (op == "<" || op == "<=" || op == ">" || op == ">=") return 5;
            if (op == "+" || op == "-") return 6;
            if (op == "*" || op == "/" || op == "%") return 7;
            return 0;
        }

        std::size_t Add(Node node) {
            nodes_.push_back(std::move(node));
            return nodes_.size() - 1;
        }

        bool Read(int minimum, int depth, std::size_t& index) {
            if (depth > 32) return Error("嵌套超过 32 层");
            if (token_.empty()) return Error("缺少值");
            const auto head = token_;
            if (head == "(") {
                if (!Next() || !Read(1, depth + 1, index)) return false;
                if (token_ != ")") return Error("缺少右括号");
                if (!Next()) return false;
            } else if (head == "!" || head == "-" || head == "+") {
                if (!Next() || !Read(8, depth + 1, index)) return false;
                index = Add(Node{std::string("u") + std::string(head), index});
            } else {
                if (!Next()) return false;
                if (token_=="(") {
                    const auto count=Arity(head);
                    if (!count) return Error("未定义函数 "+std::string(head));
                    Node call{"call:"+std::string(head)};
                    std::array<std::size_t*,3> values{&call.first,&call.second,&call.third};
                    for (std::size_t i=0; i<count; ++i) {
                        if (i && token_!=",") return Error("函数参数之间需要逗号");
                        if (!Next() || !Read(1,depth+1,*values[i])) return false;
                    }
                    if (token_!=")") return Error("函数参数数量不符或缺少右括号");
                    if (!Next()) return false;
                    index=Add(std::move(call));
                } else if (const auto slot=slots_.find(std::string(head));slot!=slots_.end()) {
                    index=Add(Node{"input",slot->second});
                } else {
                    Node node{"literal"};
                    if (head=="pi") node.literal=Scalar(std::numbers::pi);
                    else if (!Literal(head,node.literal)) return Error("输入未声明、常量不合法或超出精确范围");
                    index=Add(std::move(node));
                }
            }
            while (Precedence(token_) >= minimum) {
                const auto op = token_;
                Node node{std::string(op), index};
                if (!Next() || !Read(op == "?" ? 1 : Precedence(op) + 1, depth + 1, node.second)) return false;
                if (op == "?") {
                    if (token_ != ":") return Error("条件选择缺少冒号和否则分支");
                    if (!Next() || !Read(1, depth + 1, node.third)) return false;
                }
                index = Add(std::move(node));
            }
            return true;
        }
    public:
        Parser(std::string_view source, const std::map<std::string, std::size_t>& slots,
               std::vector<Node>& nodes, std::string& error)
            : source_(source), slots_(slots), nodes_(nodes), error_(error) {}

        bool Parse() {
            std::size_t root{};
            if (!Next() || !Read(1, 0, root)) return false;
            return token_.empty() || Error("有多余内容或不支持的函数调用");
        }
    };

    bool Eval(std::size_t index, std::span<const Scalar> args, Scalar& out, std::string& error) const {
        const auto& node = nodes_[index];
        if (node.op == "literal") { out = node.literal; return true; }
        if (node.op == "input") { out = args[node.first]; return true; }
        if (node.op.starts_with("call:")) {
            const auto name=std::string_view(node.op).substr(5);
            const std::array ids{node.first,node.second,node.third};
            std::array<f64,3> values{};
            for (std::size_t i=0;i<Arity(name);++i) {
                Scalar arg;
                if (!Eval(ids[i],args,arg,error)) return false;
                if (!arg.IsNumeric()) return Fail(error,"函数 "+std::string(name)+" 需要数值输入");
                values[i]=Real(arg);
            }
            return Apply(name,values,out,error);
        }
        Scalar left;
        if (!Eval(node.first, args, left, error)) return false;
        if (node.op=="u+" || node.op=="u-" || node.op=="u!")
            return Unary(std::string_view(node.op).substr(1),left,out,error);
        if (node.op=="?" || node.op=="&&" || node.op=="||") {
            const auto* flag=std::get_if<bool>(&left.StorageValue());
            if (!flag) return Fail(error, "条件和逻辑运算需要布尔值");
            if (node.op == "?") return Eval(*flag ? node.second : node.third, args, out, error);
            if ((node.op == "&&" && !*flag) || (node.op == "||" && *flag)) { out = left; return true; }
            if (!Eval(node.second, args, out, error)) return false;
            return std::holds_alternative<bool>(out.StorageValue()) || Fail(error, "逻辑运算需要布尔值");
        }
        Scalar right;
        return Eval(node.second, args, right, error) && Binary(node.op, left, right, out, error);
    }
public:
    bool Compile(std::string_view source, const std::map<std::string, std::size_t>& slots, std::string& error) {
        if (source.empty() || source.size() > 1024) return Fail(error, "请填写 1024 字节以内的表达式");
        if (slots.contains("true") || slots.contains("false") || slots.contains("null"))
            return Fail(error, "不能将 JSON 常量作为输入名");
        nodes_.clear();
        return Parser(source, slots, nodes_, error).Parse();
    }
    bool Run(std::span<const Scalar> args, Scalar& out, std::string& error) const {
        return Eval(nodes_.size() - 1, args, out, error);
    }
};
} // namespace worldloom::apps::computation::typed
