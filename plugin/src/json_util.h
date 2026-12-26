#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace ts3sb {

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

inline std::string jsonQuote(const std::string& s) {
    return "\"" + jsonEscape(s) + "\"";
}

// Lightweight flat/nested JSON string/bool/int extractor for trusted local backend NDJSON.
inline size_t skipWs(const std::string& s, size_t i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
    return i;
}

inline bool parseJsonStringAt(const std::string& s, size_t& pos, std::string& out) {
    pos = skipWs(s, pos);
    if (pos >= s.size() || s[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < s.size()) {
        char c = s[pos++];
        if (c == '"') return true;
        if (c == '\\') {
            if (pos >= s.size()) return false;
            char esc = s[pos++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    if (pos + 4 > s.size()) return false;
                    unsigned int cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        char h = s[pos++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= (h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                        else return false;
                    }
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
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

inline size_t skipJsonValue(const std::string& s, size_t pos) {
    pos = skipWs(s, pos);
    if (pos >= s.size()) return pos;
    char c = s[pos];
    if (c == '"') {
        std::string tmp;
        parseJsonStringAt(s, pos, tmp);
        return pos;
    }
    if (c == '{' || c == '[') {
        char open = c;
        char close = (c == '{') ? '}' : ']';
        int depth = 0;
        bool inStr = false;
        while (pos < s.size()) {
            char ch = s[pos++];
            if (inStr) {
                if (ch == '\\' && pos < s.size()) ++pos;
                else if (ch == '"') inStr = false;
            } else {
                if (ch == '"') inStr = true;
                else if (ch == open) ++depth;
                else if (ch == close) {
                    --depth;
                    if (depth == 0) return pos;
                }
            }
        }
        return pos;
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\r' && s[pos] != '\n') {
        ++pos;
    }
    return pos;
}

// Finds a top-level field value range [valStart, valEnd) inside a JSON object string.
inline bool findJsonField(const std::string& obj, const std::string& key, size_t& valStart, size_t& valEnd) {
    size_t pos = skipWs(obj, 0);
    if (pos >= obj.size() || obj[pos] != '{') return false;
    ++pos;
    while (pos < obj.size()) {
        pos = skipWs(obj, pos);
        if (pos >= obj.size() || obj[pos] == '}') return false;
        if (obj[pos] == ',') { ++pos; continue; }
        std::string k;
        if (!parseJsonStringAt(obj, pos, k)) return false;
        pos = skipWs(obj, pos);
        if (pos >= obj.size() || obj[pos] != ':') return false;
        ++pos;
        pos = skipWs(obj, pos);
        size_t start = pos;
        size_t end = skipJsonValue(obj, pos);
        if (k == key) {
            valStart = start;
            valEnd = end;
            return true;
        }
        pos = end;
    }
    return false;
}

inline bool getJsonString(const std::string& obj, const std::string& key, std::string& out) {
    size_t vs = 0, ve = 0;
    if (!findJsonField(obj, key, vs, ve)) return false;
    size_t p = vs;
    return parseJsonStringAt(obj, p, out);
}

inline bool getJsonBool(const std::string& obj, const std::string& key, bool& out) {
    size_t vs = 0, ve = 0;
    if (!findJsonField(obj, key, vs, ve)) return false;
    std::string raw = obj.substr(vs, ve - vs);
    if (raw == "true") { out = true; return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

inline bool getJsonUInt64(const std::string& obj, const std::string& key, uint64_t& out) {
    size_t vs = 0, ve = 0;
    if (!findJsonField(obj, key, vs, ve)) return false;
    std::string raw = obj.substr(vs, ve - vs);
    if (raw.empty() || (raw[0] < '0' || raw[0] > '9')) return false;
    char* endPtr = nullptr;
    unsigned long long v = std::strtoull(raw.c_str(), &endPtr, 10);
    if (endPtr == raw.c_str() || *endPtr != '\0') return false;
    out = static_cast<uint64_t>(v);
    return true;
}

// Splits a JSON array of objects into raw object substrings.
inline std::vector<std::string> getJsonObjectArray(const std::string& obj, const std::string& key) {
    std::vector<std::string> result;
    size_t vs = 0, ve = 0;
    if (!findJsonField(obj, key, vs, ve)) return result;
    if (vs >= ve || obj[vs] != '[') return result;
    size_t pos = vs + 1;
    while (pos < ve) {
        pos = skipWs(obj, pos);
        if (pos >= ve || obj[pos] == ']') break;
        if (obj[pos] == ',') { ++pos; continue; }
        size_t itemStart = pos;
        size_t itemEnd = skipJsonValue(obj, pos);
        if (itemStart < itemEnd && obj[itemStart] == '{') {
            result.push_back(obj.substr(itemStart, itemEnd - itemStart));
        }
        pos = itemEnd;
    }
    return result;
}

} // namespace ts3sb
