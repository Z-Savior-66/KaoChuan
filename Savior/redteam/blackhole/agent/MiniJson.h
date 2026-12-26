// 只读的极简 JSON：服务端指令、指令回执都用它解。
// 支持 object / array / string / number / bool / null，够用且不引第三方库。
#pragma once

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bh {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    static Json Parse(const std::string& text) {
        size_t i = 0;
        Json v = ParseValue(text, i);
        return v;
    }

    Type type() const { return type_; }
    bool isObject() const { return type_ == Type::Object; }
    bool isArray() const { return type_ == Type::Array; }
    bool isString() const { return type_ == Type::String; }
    bool isNumber() const { return type_ == Type::Number; }

    const Json& operator[](const std::string& key) const {
        static const Json kNull;
        auto it = object_.find(key);
        return it == object_.end() ? kNull : it->second;
    }
    const std::vector<Json>& items() const { return array_; }

    std::string str(const std::string& fallback = "") const {
        return type_ == Type::String ? string_ : fallback;
    }
    double num(double fallback = 0) const { return type_ == Type::Number ? number_ : fallback; }
    long long integer(long long fallback = 0) const {
        return type_ == Type::Number ? static_cast<long long>(number_) : fallback;
    }
    bool boolean(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
    bool present() const { return type_ != Type::Null; }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0;
    std::string string_;
    std::vector<Json> array_;
    std::map<std::string, Json> object_;

    static void Skip(const std::string& s, size_t& i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    }

    static std::string ParseString(const std::string& s, size_t& i) {
        std::string out;
        if (i >= s.size() || s[i] != '"') return out;
        ++i;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') break;
            if (c != '\\') { out.push_back(c); continue; }
            if (i >= s.size()) break;
            char e = s[i++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u': {
                    if (i + 4 > s.size()) { i = s.size(); break; }
                    unsigned cp = static_cast<unsigned>(strtoul(s.substr(i, 4).c_str(), nullptr, 16));
                    i += 4;
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: out.push_back(e); break;
            }
        }
        return out;
    }

    static Json ParseValue(const std::string& s, size_t& i) {
        Skip(s, i);
        Json v;
        if (i >= s.size()) return v;
        char c = s[i];
        if (c == '{') {
            v.type_ = Type::Object;
            ++i;
            Skip(s, i);
            if (i < s.size() && s[i] == '}') { ++i; return v; }
            while (i < s.size()) {
                Skip(s, i);
                std::string key = ParseString(s, i);
                Skip(s, i);
                if (i < s.size() && s[i] == ':') ++i;
                v.object_[key] = ParseValue(s, i);
                Skip(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') ++i;
                break;
            }
        } else if (c == '[') {
            v.type_ = Type::Array;
            ++i;
            Skip(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return v; }
            while (i < s.size()) {
                v.array_.push_back(ParseValue(s, i));
                Skip(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') ++i;
                break;
            }
        } else if (c == '"') {
            v.type_ = Type::String;
            v.string_ = ParseString(s, i);
        } else if (s.compare(i, 4, "true") == 0) {
            v.type_ = Type::Bool; v.bool_ = true; i += 4;
        } else if (s.compare(i, 5, "false") == 0) {
            v.type_ = Type::Bool; v.bool_ = false; i += 5;
        } else if (s.compare(i, 4, "null") == 0) {
            i += 4;
        } else {
            size_t start = i;
            while (i < s.size() && (isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-' ||
                                    s[i] == '+' || s[i] == '.' || s[i] == 'e' || s[i] == 'E')) {
                ++i;
            }
            if (i > start) {
                v.type_ = Type::Number;
                v.number_ = strtod(s.substr(start, i - start).c_str(), nullptr);
            }
        }
        return v;
    }
};

}  // namespace bh
