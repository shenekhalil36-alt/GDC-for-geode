#include <algorithm>
#include <cctype>
#include <climits>
// GDC+ compiler (C++ port of gdcplus.py). See gdc_compiler.hpp.
#include "gdc_compiler.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gdc {

namespace {

constexpr double GRID = 30.0;
constexpr double TRIGGER_GRID_Y = 11.0;

// Compile / runtime errors are recorded here instead of being thrown.
// Geode 6.2.0 on Android hooks __class_type_info::can_catch and reads the
// first word of the thrown object as a vtable pointer, so a non-polymorphic
// throw (plain struct) SIGSEGVs before any catch handler can run.
struct CompileErrorState {
    bool has = false;
    std::string message;
    int line = 1;
    int col = 1;
};

thread_local CompileErrorState g_error;

void resetError() { g_error = {}; }

bool failed() { return g_error.has; }

void fail(const std::string& msg, int line, int col) {
    if (g_error.has) return;
    g_error.has = true;
    g_error.message = msg;
    g_error.line = line;
    g_error.col = col;
}

CompileResult errorResult() {
    CompileResult r;
    r.ok = false;
    r.errorMessage = g_error.message.empty() ? "internal compiler error" : g_error.message;
    r.errorLine = g_error.line > 0 ? g_error.line : 1;
    r.errorCol = g_error.col > 0 ? g_error.col : 1;
    return r;
}

// ---------------------------------------------------------------- formatting

// Python repr() of a string, used in error messages.
std::string pyRepr(const std::string& s) {
    bool hasSingle = s.find('\'') != std::string::npos;
    bool hasDouble = s.find('"') != std::string::npos;
    char q = (hasSingle && !hasDouble) ? '"' : '\'';
    std::string out(1, q);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == static_cast<unsigned char>(q)) { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20 || c == 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\x%02x", c);
            out += buf;
        } else out += static_cast<char>(c);
    }
    out += q;
    return out;
}

std::string intToStr(long long v) { return std::to_string(v); }

bool isIntegral(double v) { return std::isfinite(v) && v == std::floor(v); }

bool fitsLongLong(double v) {
    return std::isfinite(v) && v >= static_cast<double>(LLONG_MIN) && v < 9223372036854775808.0;
}

// Python: str(int(v)) when integral, else repr(v)
std::string numText(double v) {
    if (!std::isfinite(v)) return "0";
    if (isIntegral(v) && std::fabs(v) < 1e18 && fitsLongLong(v)) return intToStr(static_cast<long long>(v));
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    std::string s = buf;
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos) s += ".0";
    return s;
}

// Python fmt_num
std::string fmtNum(double v) {
    if (!std::isfinite(v)) return "0";
    if (isIntegral(v) && std::fabs(v) < 1e15 && fitsLongLong(v)) return intToStr(static_cast<long long>(v));
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0" || s.empty()) return "0";
    return s;
}

// ---------------------------------------------------------------- lexer

enum class TK { Number, String, Color, Ident, Keyword, Op, Eof };

struct Token {
    TK kind;
    std::string text;   // ident/keyword/op/string/color
    double num = 0;     // number
    int line = 0;
    int col = 0;
};

bool isKeyword(const std::string& w) {
    static const std::set<std::string> kw = {"level", "let", "for", "in", "fn", "group", "item", "blockid", "if", "else", "return", "true", "false"};
    return kw.count(w) > 0;
}

// Geometry Dash text objects store key 31 as standard Base64 of the UTF-8 bytes
// (the editor default is 31,QQ== for the letter "A").
std::string gdBase64(const std::string& raw) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, valb = -6;
    for (unsigned char c : raw) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kTable[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kTable[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || static_cast<unsigned char>(c) >= 0x80; }
bool isAlnum(char c) { return isAlpha(c) || isDigit(c); }
bool isHex(char c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool isSpaceOrTab(char c) { return c == ' ' || c == '\t'; }

bool isMarkdownFenceLine(const std::string& line) {
    size_t i = 0;
    while (i < line.size() && isSpaceOrTab(line[i])) i++;
    if (i + 3 > line.size() || line[i] != '`' || line[i + 1] != '`' || line[i + 2] != '`') return false;
    i += 3;
    while (i < line.size() && (isAlnum(line[i]) || line[i] == '+' || line[i] == '-' || line[i] == '_' || line[i] == '.')) i++;
    while (i < line.size() && (isSpaceOrTab(line[i]) || line[i] == '\r')) i++;
    return i == line.size();
}

size_t lineEndIndex(const std::string& s, size_t start) {
    size_t i = start;
    while (i < s.size() && s[i] != '\n' && s[i] != '\r') i++;
    return i;
}

size_t skipLineBreak(const std::string& s, size_t i) {
    if (i < s.size() && s[i] == '\r') i++;
    if (i < s.size() && s[i] == '\n') i++;
    return i;
}

// If the source was copied from chat, drop a leading ``` / ```gdc fence line
// and a matching trailing ``` fence line so the inner GDC+ still compiles.
std::string stripMarkdownCodeFences(std::string source) {
    if (source.empty()) return source;
    size_t firstEnd = lineEndIndex(source, 0);
    if (!isMarkdownFenceLine(source.substr(0, firstEnd))) return source;

    size_t body = skipLineBreak(source, firstEnd);
    std::string rest = source.substr(body);

    size_t end = rest.size();
    while (end > 0 && (rest[end - 1] == '\n' || rest[end - 1] == '\r')) end--;
    size_t lastStart = end;
    while (lastStart > 0 && rest[lastStart - 1] != '\n' && rest[lastStart - 1] != '\r') lastStart--;
    if (isMarkdownFenceLine(rest.substr(lastStart, end - lastStart))) {
        rest.resize(lastStart);
    }
    return rest;
}

// length in characters (UTF-8 code points), matching Python string indexing
size_t charLen(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++;
    return n;
}

std::vector<Token> tokenize(const std::string& src) {
    std::vector<Token> tokens;
    size_t i = 0, n = src.size();
    int line = 1, col = 1;
    auto adv = [&](size_t k = 1) {
        for (size_t j = 0; j < k && i < n; j++) {
            unsigned char c = static_cast<unsigned char>(src[i]);
            if (c == '\n') { line += 1; col = 1; }
            else if ((c & 0xC0) != 0x80) { col += 1; }
            i += 1;
        }
    };
    auto starts = [&](const char* p) { return src.compare(i, std::char_traits<char>::length(p), p) == 0; };

    while (i < n) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { adv(); continue; }
        if (starts("//")) {
            while (i < n && src[i] != '\n') adv();
            continue;
        }
        if (starts("/*")) {
            int sl = line, sc = col;
            adv(2);
            while (i < n && !starts("*/")) adv();
            if (i >= n) {
                fail("unterminated block comment", sl, sc);
                return tokens;
            }
            adv(2);
            continue;
        }
        int sl = line, sc = col;
        if (isDigit(c) || (c == '.' && i + 1 < n && isDigit(src[i + 1]) && !starts(".."))) {
            size_t j = i;
            while (j < n && isDigit(src[j])) j++;
            if (j < n && src[j] == '.' && src.compare(j, 2, "..") != 0) {
                j++;
                while (j < n && isDigit(src[j])) j++;
            }
            std::string text = src.substr(i, j - i);
            adv(j - i);
            Token t{TK::Number, text, std::strtod(text.c_str(), nullptr), sl, sc};
            tokens.push_back(t);
            continue;
        }
        if (c == '"') {
            adv();
            std::string buf;
            while (i < n && src[i] != '"') {
                if (src[i] == '\n') {
                    fail("unterminated string", sl, sc);
                    return tokens;
                }
                if (src[i] == '\\' && i + 1 < n) {
                    char nxt = src[i + 1];
                    char mapped = nxt;
                    if (nxt == 'n') mapped = '\n';
                    else if (nxt == 't') mapped = '\t';
                    buf += mapped;
                    adv(2);
                    continue;
                }
                buf += src[i];
                adv();
            }
            if (i >= n) {
                fail("unterminated string", sl, sc);
                return tokens;
            }
            adv();
            tokens.push_back(Token{TK::String, buf, 0, sl, sc});
            continue;
        }
        if (c == '#') {
            // "# comment", "## heading", or a lone "#" are line comments.
            // Colors start with a hex digit immediately after '#'.
            if (i + 1 >= n) {
                adv();
                continue;
            }
            char next = src[i + 1];
            if (next == '#' || next == ' ' || next == '\t' || next == '\r' || next == '\n') {
                while (i < n && src[i] != '\n') adv();
                continue;
            }
            adv();
            size_t j = i;
            while (j < n && isHex(src[j])) j++;
            std::string hexd = src.substr(i, j - i);
            if (hexd.size() == 3 || hexd.size() == 4) {
                std::string e;
                for (size_t k = 0; k < hexd.size(); k++) { e += hexd[k]; e += hexd[k]; }
                hexd = e;
            }
            if (hexd.size() != 6 && hexd.size() != 8) {
                fail("a color must be #RGB, #RGBA, #RRGGBB or #RRGGBBAA", sl, sc);
                return tokens;
            }
            adv(j - i);
            for (auto& h : hexd) h = static_cast<char>(std::toupper(static_cast<unsigned char>(h)));
            tokens.push_back(Token{TK::Color, "#" + hexd, 0, sl, sc});
            continue;
        }
        if (isAlpha(c) || c == '_') {
            size_t j = i;
            while (j < n && (isAlnum(src[j]) || src[j] == '_')) j++;
            std::string word = src.substr(i, j - i);
            adv(j - i);
            tokens.push_back(Token{isKeyword(word) ? TK::Keyword : TK::Ident, word, 0, sl, sc});
            continue;
        }
        std::string two = src.substr(i, 2);
        static const std::set<std::string> twoChar = {"..", "==", "!=", "<=", ">=", "&&", "||"};
        if (two.size() == 2 && twoChar.count(two)) {
            adv(2);
            tokens.push_back(Token{TK::Op, two, 0, sl, sc});
            continue;
        }
        static const std::string oneChar = "+-*/%(){},;:=<>!.";
        if (oneChar.find(c) != std::string::npos) {
            adv();
            tokens.push_back(Token{TK::Op, std::string(1, c), 0, sl, sc});
            continue;
        }
        // unexpected character: report the whole UTF-8 character
        size_t len = 1;
        unsigned char uc = static_cast<unsigned char>(c);
        if ((uc & 0xE0) == 0xC0) len = 2; else if ((uc & 0xF0) == 0xE0) len = 3; else if ((uc & 0xF8) == 0xF0) len = 4;
        fail("unexpected character " + pyRepr(src.substr(i, len)), sl, sc);
        return tokens;
    }
    tokens.push_back(Token{TK::Eof, "", 0, line, col});
    return tokens;
}

// ---------------------------------------------------------------- AST

enum class EK { Num, Str, Color, Bool, Var, Unary, Binary, Call };
enum class SK { Let, Assign, Call, For, Fn, Group, Item, BlockId, If, Return };

struct Expr;
struct Stmt;
using ExprP = std::shared_ptr<Expr>;
using StmtP = std::shared_ptr<Stmt>;

struct Arg {
    std::optional<std::string> name;
    ExprP value;
    int line;
    int col;
};

struct Expr {
    EK kind;
    int line = 0, col = 0;
    double num = 0;
    std::string str;
    bool b = false;
    std::string op;
    ExprP left, right;
    std::vector<Arg> args;
};

struct LevelProp {
    std::string key;
    ExprP value;
    int line, col;
};

struct LevelDecl {
    std::string name;
    std::vector<LevelProp> props;
};

struct Stmt {
    SK kind;
    int line = 0, col = 0;
    std::string name;
    ExprP expr;
    ExprP start, end, cond;
    std::shared_ptr<struct CallHolder> call;
    std::vector<std::string> params;
    std::vector<StmtP> body;
    std::vector<StmtP> orelse;
};

struct CallHolder { ExprP call; };

struct Program {
    std::optional<LevelDecl> level;
    std::vector<StmtP> body;
};

ExprP mkExpr(EK k, int line, int col) {
    auto e = std::make_shared<Expr>();
    e->kind = k; e->line = line; e->col = col;
    return e;
}
StmtP mkStmt(SK k, int line, int col) {
    auto s = std::make_shared<Stmt>();
    s->kind = k; s->line = line; s->col = col;
    return s;
}

bool isObjectCall(const std::string& n);
bool isTriggerCall(const std::string& n);

// ---------------------------------------------------------------- parser

class Parser {
public:
    explicit Parser(std::vector<Token> toks) : toks_(std::move(toks)) {}

    Program parse() {
        Program prog;
        if (isKw("level")) {
            prog.level = levelDecl();
            if (failed()) return prog;
        }
        while (peek().kind != TK::Eof) {
            if (failed()) return prog;
            if (isKw("level")) {
                const Token& t = peek();
                fail("only one level header is allowed, and it must come first", t.line, t.col);
                return prog;
            }
            prog.body.push_back(statement());
        }
        return prog;
    }

private:
    std::vector<Token> toks_;
    size_t p_ = 0;
    int depth_ = 0;
    static constexpr int kMaxParseDepth = 64;

    struct DepthGuard {
        Parser& parser;
        int line;
        int col;
        DepthGuard(Parser& p, int line, int col) : parser(p), line(line), col(col) {
            if (++parser.depth_ > kMaxParseDepth) {
                fail("nesting is too deep", line, col);
            }
        }
        ~DepthGuard() { --parser.depth_; }
    };

    const Token& peek(size_t k = 0) const { return toks_[std::min(p_ + k, toks_.size() - 1)]; }
    const Token& next() {
        const Token& t = toks_[p_];
        if (t.kind != TK::Eof) p_++;
        return t;
    }
    bool isOp(const std::string& op, size_t k = 0) const { const Token& t = peek(k); return t.kind == TK::Op && t.text == op; }
    bool isKw(const std::string& kw, size_t k = 0) const { const Token& t = peek(k); return t.kind == TK::Keyword && t.text == kw; }

    static std::string pyFloatRepr(double v) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.16g", v);
        std::string s = buf;
        if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find("inf") == std::string::npos && s.find("nan") == std::string::npos) s += ".0";
        return s;
    }
    static std::string describe(const Token& t) {
        if (t.kind == TK::Eof) return "end of file";
        if (t.kind == TK::Number) return pyFloatRepr(t.num);
        return pyRepr(t.text);
    }

    void expectOp(const std::string& op, const std::string& what = "") {
        if (failed()) return;
        if (!isOp(op)) {
            const Token& t = peek();
            std::string got = describe(t);
            fail("expected " + (what.empty() ? pyRepr(op) : what) + " but found " + got, t.line, t.col);
            return;
        }
        next();
    }

    Token expectIdent(const std::string& what = "a name") {
        const Token& t = peek();
        if (t.kind != TK::Ident) {
            std::string got = describe(t);
            fail("expected " + what + " but found " + got, t.line, t.col);
            return t;
        }
        return next();
    }

    LevelDecl levelDecl() {
        const Token& t = next();
        int tl = t.line, tc = t.col;
        const Token& nameTok = peek();
        if (nameTok.kind != TK::String) {
            fail("expected a level name in quotes, e.g. level \"My Level\", but found " + describe(nameTok), nameTok.line, nameTok.col);
            return {};
        }
        LevelDecl decl;
        decl.name = nameTok.text;
        next();
        expectOp("{", "'{' after the level name");
        if (failed()) return {};
        while (!isOp("}")) {
            if (failed()) return {};
            if (peek().kind == TK::Eof) {
                fail("unclosed level header, expected '}'", tl, tc);
                return {};
            }
            const Token& k = peek();
            if (k.kind != TK::Ident && k.kind != TK::Keyword) {
                fail("expected a level setting name but found " + describe(k), k.line, k.col);
                return {};
            }
            Token kt = next();
            expectOp(":", "':' after the level setting name");
            if (failed()) return {};
            ExprP v = expression();
            if (failed()) return {};
            decl.props.push_back(LevelProp{kt.text, v, kt.line, kt.col});
            if (isOp(";")) next();
        }
        next();
        return decl;
    }

    std::vector<StmtP> block() {
        const Token& open = peek();
        int ol = open.line, oc = open.col;
        DepthGuard guard(*this, ol, oc);
        if (failed()) return {};
        expectOp("{", "'{'");
        if (failed()) return {};
        std::vector<StmtP> body;
        while (!isOp("}")) {
            if (failed()) return {};
            if (peek().kind == TK::Eof) {
                fail("unclosed block, expected '}'", ol, oc);
                return {};
            }
            body.push_back(statement());
        }
        next();
        return body;
    }

    StmtP statement() {
        DepthGuard guard(*this, peek().line, peek().col);
        if (failed()) return nullptr;
        Token t = peek();
        if (t.kind == TK::Keyword) {
            if (t.text == "let") return letStmt();
            if (t.text == "for") return forStmt();
            if (t.text == "fn") return fnDecl();
            if (t.text == "group") return groupStmt();
            if (t.text == "item") return itemStmt();
            if (t.text == "blockid") return blockIdStmt();
            if (t.text == "if") return ifStmt();
            if (t.text == "return") {
                next();
                ExprP expr;
                if (!isOp(";")) expr = expression();
                if (failed()) return nullptr;
                expectOp(";", "';' after return");
                if (failed()) return nullptr;
                auto s = mkStmt(SK::Return, t.line, t.col);
                s->expr = expr;
                return s;
            }
            fail("unexpected keyword " + pyRepr(t.text), t.line, t.col);
            return nullptr;
        }
        if (t.kind == TK::Ident) {
            if (isOp("=", 1)) {
                next(); next();
                ExprP expr = expression();
                if (failed()) return nullptr;
                expectOp(";", "';' after assignment");
                if (failed()) return nullptr;
                auto s = mkStmt(SK::Assign, t.line, t.col);
                s->name = t.text; s->expr = expr;
                return s;
            }
            if (isOp("(", 1)) {
                ExprP call = this->call();
                if (failed() || !call) return nullptr;
                expectOp(";", "';' after " + call->str + "(...)");
                if (failed()) return nullptr;
                auto s = mkStmt(SK::Call, t.line, t.col);
                s->call = std::make_shared<CallHolder>();
                s->call->call = call;
                return s;
            }
            fail("unexpected name " + pyRepr(t.text) + "; did you mean to call it or assign to it?", t.line, t.col);
            return nullptr;
        }
        if (isOp(";")) {
            next();
            auto s = mkStmt(SK::Call, t.line, t.col);
            s->call = std::make_shared<CallHolder>();
            return s;
        }
        fail("unexpected " + describe(t), t.line, t.col);
        return nullptr;
    }

    StmtP letStmt() {
        Token t = next();
        Token name = expectIdent("a variable name after 'let'");
        if (failed()) return nullptr;
        expectOp("=", "'=' in let statement");
        if (failed()) return nullptr;
        ExprP expr = expression();
        if (failed()) return nullptr;
        expectOp(";", "';' after let statement");
        if (failed()) return nullptr;
        auto s = mkStmt(SK::Let, t.line, t.col);
        s->name = name.text; s->expr = expr;
        return s;
    }

    StmtP forStmt() {
        Token t = next();
        Token var = expectIdent("a loop variable after 'for'");
        if (failed()) return nullptr;
        if (!isKw("in")) {
            const Token& k = peek();
            fail("expected 'in' but found " + describe(k), k.line, k.col);
            return nullptr;
        }
        next();
        ExprP start = expression();
        if (failed()) return nullptr;
        expectOp("..", "'..' between the range start and end");
        if (failed()) return nullptr;
        ExprP end = expression();
        if (failed()) return nullptr;
        auto body = block();
        if (failed()) return nullptr;
        auto s = mkStmt(SK::For, t.line, t.col);
        s->name = var.text; s->start = start; s->end = end; s->body = std::move(body);
        return s;
    }

    StmtP fnDecl() {
        Token t = next();
        Token name = expectIdent("a function name after 'fn'");
        if (failed()) return nullptr;
        if (isObjectCall(name.text) || isTriggerCall(name.text)) {
            fail(pyRepr(name.text) + " is a built-in and cannot be redefined", name.line, name.col);
            return nullptr;
        }
        expectOp("(", "'(' after the function name");
        if (failed()) return nullptr;
        std::vector<std::string> params;
        while (!isOp(")")) {
            if (failed()) return nullptr;
            Token p = expectIdent("a parameter name");
            if (failed()) return nullptr;
            params.push_back(p.text);
            if (isOp(",")) next();
            else if (!isOp(")")) {
                const Token& k = peek();
                fail("expected ',' or ')' in parameter list but found " + describe(k), k.line, k.col);
                return nullptr;
            }
        }
        next();
        auto body = block();
        if (failed()) return nullptr;
        auto s = mkStmt(SK::Fn, t.line, t.col);
        s->name = name.text; s->params = std::move(params); s->body = std::move(body);
        return s;
    }

    StmtP groupStmt() {
        Token t = next();
        Token name = expectIdent("a group name after 'group'");
        if (failed()) return nullptr;
        auto body = block();
        if (failed()) return nullptr;
        auto s = mkStmt(SK::Group, t.line, t.col);
        s->name = name.text; s->body = std::move(body);
        return s;
    }

    StmtP itemStmt() {
        Token t = next();
        Token name = expectIdent("an item name after 'item'");
        if (failed()) return nullptr;
        expectOp(";", "';' after item declaration");
        if (failed()) return nullptr;
        auto s = mkStmt(SK::Item, t.line, t.col);
        s->name = name.text;
        return s;
    }

    StmtP blockIdStmt() {
        Token t = next();
        Token name = expectIdent("a collision block id name after 'blockid'");
        if (failed()) return nullptr;
        expectOp(";", "';' after blockid declaration");
        if (failed()) return nullptr;
        auto s = mkStmt(SK::BlockId, t.line, t.col);
        s->name = name.text;
        return s;
    }

    StmtP ifStmt() {
        Token t = next();
        ExprP cond = expression();
        if (failed()) return nullptr;
        auto body = block();
        if (failed()) return nullptr;
        std::vector<StmtP> orelse;
        if (isKw("else")) {
            next();
            if (isKw("if")) orelse = {ifStmt()};
            else orelse = block();
            if (failed()) return nullptr;
        }
        auto s = mkStmt(SK::If, t.line, t.col);
        s->cond = cond; s->body = std::move(body); s->orelse = std::move(orelse);
        return s;
    }

    ExprP call() {
        Token name = next();
        expectOp("(");
        if (failed()) return nullptr;
        auto c = mkExpr(EK::Call, name.line, name.col);
        c->str = name.text;
        while (!isOp(")")) {
            if (failed()) return nullptr;
            if (peek().kind == TK::Eof) {
                fail("unclosed argument list for " + name.text + "(...)", name.line, name.col);
                return nullptr;
            }
            Token k = peek();
            Arg a;
            if ((k.kind == TK::Ident || k.kind == TK::Keyword) && isOp(":", 1)) {
                next(); next();
                a.name = k.text;
                a.value = expression();
                a.line = k.line; a.col = k.col;
            } else {
                const Token& kt = peek();
                a.line = kt.line; a.col = kt.col;
                a.value = expression();
            }
            if (failed()) return nullptr;
            c->args.push_back(a);
            if (isOp(",")) next();
            else if (!isOp(")")) {
                const Token& k2 = peek();
                fail("expected ',' or ')' but found " + describe(k2), k2.line, k2.col);
                return nullptr;
            }
        }
        next();
        return c;
    }

    ExprP expression() {
        DepthGuard guard(*this, peek().line, peek().col);
        if (failed()) return nullptr;
        return orExpr();
    }

    ExprP orExpr() {
        ExprP left = andExpr();
        if (failed()) return nullptr;
        while (isOp("||")) {
            Token t = next();
            auto b = mkExpr(EK::Binary, t.line, t.col);
            b->op = "||"; b->left = left; b->right = andExpr();
            if (failed()) return nullptr;
            left = b;
        }
        return left;
    }
    ExprP andExpr() {
        ExprP left = cmpExpr();
        if (failed()) return nullptr;
        while (isOp("&&")) {
            Token t = next();
            auto b = mkExpr(EK::Binary, t.line, t.col);
            b->op = "&&"; b->left = left; b->right = cmpExpr();
            if (failed()) return nullptr;
            left = b;
        }
        return left;
    }
    ExprP cmpExpr() {
        ExprP left = addExpr();
        if (failed()) return nullptr;
        while (isOp("==") || isOp("!=") || isOp("<") || isOp(">") || isOp("<=") || isOp(">=")) {
            Token t = next();
            auto b = mkExpr(EK::Binary, t.line, t.col);
            b->op = t.text; b->left = left; b->right = addExpr();
            if (failed()) return nullptr;
            left = b;
        }
        return left;
    }
    ExprP addExpr() {
        ExprP left = mulExpr();
        if (failed()) return nullptr;
        while (isOp("+") || isOp("-")) {
            Token t = next();
            auto b = mkExpr(EK::Binary, t.line, t.col);
            b->op = t.text; b->left = left; b->right = mulExpr();
            if (failed()) return nullptr;
            left = b;
        }
        return left;
    }
    ExprP mulExpr() {
        ExprP left = unary();
        if (failed()) return nullptr;
        while (isOp("*") || isOp("/") || isOp("%")) {
            Token t = next();
            auto b = mkExpr(EK::Binary, t.line, t.col);
            b->op = t.text; b->left = left; b->right = unary();
            if (failed()) return nullptr;
            left = b;
        }
        return left;
    }
    ExprP unary() {
        DepthGuard guard(*this, peek().line, peek().col);
        if (failed()) return nullptr;
        if (isOp("-") || isOp("!")) {
            Token t = next();
            auto u = mkExpr(EK::Unary, t.line, t.col);
            u->op = t.text; u->left = unary();
            if (failed()) return nullptr;
            return u;
        }
        return primary();
    }
    ExprP primary() {
        Token t = peek();
        if (t.kind == TK::Number) {
            next();
            const Token& nx = peek();
            std::string nt = numText(t.num);
            if (nx.kind == TK::Ident && nx.text == "x" && nx.line == t.line && nx.col == t.col + static_cast<int>(charLen(nt))) {
                next();
                auto s = mkExpr(EK::Str, t.line, t.col);
                s->str = nt + "x";
                return s;
            }
            auto e = mkExpr(EK::Num, t.line, t.col);
            e->num = t.num;
            return e;
        }
        if (t.kind == TK::String) { next(); auto e = mkExpr(EK::Str, t.line, t.col); e->str = t.text; return e; }
        if (t.kind == TK::Color) { next(); auto e = mkExpr(EK::Color, t.line, t.col); e->str = t.text; return e; }
        if (t.kind == TK::Keyword && (t.text == "true" || t.text == "false")) {
            next();
            auto e = mkExpr(EK::Bool, t.line, t.col);
            e->b = t.text == "true";
            return e;
        }
        if (t.kind == TK::Ident) {
            if (isOp("(", 1)) return call();
            next();
            auto e = mkExpr(EK::Var, t.line, t.col);
            e->str = t.text;
            return e;
        }
        if (isOp("(")) {
            next();
            ExprP e = expression();
            if (failed()) return nullptr;
            expectOp(")", "')'");
            if (failed()) return nullptr;
            return e;
        }
        fail("expected a value but found " + describe(t), t.line, t.col);
        return nullptr;
    }
};

// ---------------------------------------------------------------- values

enum class VT { Num, Bool, Str, Group, Item, Color, None };

struct Value {
    VT type = VT::None;
    double num = 0;
    bool b = false;
    std::string str;  // text, group name, or color hex

    static Value number(double v) { Value x; x.type = VT::Num; x.num = v; return x; }
    static Value boolean(bool v) { Value x; x.type = VT::Bool; x.b = v; return x; }
    static Value text(std::string v) { Value x; x.type = VT::Str; x.str = std::move(v); return x; }
    static Value group(std::string v) { Value x; x.type = VT::Group; x.str = std::move(v); return x; }
    static Value item(std::string v) { Value x; x.type = VT::Item; x.str = std::move(v); return x; }
    static Value color(std::string v) { Value x; x.type = VT::Color; x.str = std::move(v); return x; }
    static Value none() { return Value{}; }
};

std::string typeName(const Value& v) {
    switch (v.type) {
        case VT::Bool: return "bool";
        case VT::Num: return "number";
        case VT::Str: return "text";
        case VT::Group: return "group";
        case VT::Item: return "item";
        case VT::Color: return "color";
        default: return "nothing";
    }
}

std::string show(const Value& v) {
    switch (v.type) {
        case VT::Bool: return v.b ? "true" : "false";
        case VT::Num: return fmtNum(v.num);
        case VT::Group: return v.str;
        case VT::Item: return v.str;
        case VT::Color: return v.str;
        case VT::None: return "None";
        default: return v.str;
    }
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

const std::map<std::string, std::string>& namedColors() {
    static const std::map<std::string, std::string> m = {
        {"red", "#FF0000"}, {"green", "#00FF00"}, {"blue", "#0000FF"},
        {"yellow", "#FFFF00"}, {"orange", "#FF8C00"}, {"purple", "#800080"},
        {"pink", "#FF69B4"}, {"cyan", "#00FFFF"}, {"white", "#FFFFFF"},
        {"black", "#000000"}, {"gray", "#808080"}, {"grey", "#808080"},
        {"brown", "#8B4513"}, {"gold", "#FFD700"}, {"lime", "#32CD32"},
        {"navy", "#000080"}, {"teal", "#008080"},
    };
    return m;
}

bool isNamedColor(const std::string& name) {
    return namedColors().count(lower(name)) > 0;
}

std::string canonicalColorArg(std::string name) {
    if (name == "colour") return "color";
    return name;
}

std::string canonicalTriggerName(const std::string& name) {
    if (name == "colour_trigger") return "color_trigger";
    return name;
}

// Accepts #RGB / #RGBA / #RRGGBB / #RRGGBBAA (optional '#'). Never throws; invalid input becomes white.
// RGB is always 6 hex digits. Alpha is kept when the source had 4 or 8 digits.
std::string normalizeHexColor(std::string hex, int* alphaOut = nullptr) {
    if (alphaOut) *alphaOut = 255;
    if (!hex.empty() && hex[0] == '#') hex.erase(hex.begin());
    for (char& c : hex) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (char c : hex) if (!isHexDigit(c)) return "#FFFFFF";
    if (hex.size() == 3 || hex.size() == 4) {
        std::string expanded;
        for (size_t k = 0; k < hex.size(); k++) { expanded += hex[k]; expanded += hex[k]; }
        hex = std::move(expanded);
    }
    if (hex.size() != 6 && hex.size() != 8) return "#FFFFFF";
    for (char c : hex) if (!isHexDigit(c)) return "#FFFFFF";
    if (hex.size() == 8) {
        if (alphaOut) *alphaOut = static_cast<int>(std::strtol(hex.substr(6, 2).c_str(), nullptr, 16));
        hex.resize(6);
    }
    return "#" + hex;
}

void rgbOf(const std::string& hex, int& r, int& g, int& b) {
    std::string h = normalizeHexColor(hex);
    auto part = [&](size_t i) {
        if (i + 2 > h.size()) return 255;
        return static_cast<int>(std::strtol(h.substr(i, 2).c_str(), nullptr, 16));
    };
    r = part(1); g = part(3); b = part(5);
}

std::string opacityText(int alpha) {
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    if (alpha == 255) return "1";
    if (alpha == 0) return "0";
    return fmtNum(static_cast<double>(alpha) / 255.0);
}

// ---------------------------------------------------------------- built-ins

const std::map<std::string, int>& pads() {
    static const std::map<std::string, int> m = {{"yellow", 35}, {"pink", 140}, {"red", 1332}, {"blue", 67}};
    return m;
}
const std::map<std::string, int>& orbs() {
    static const std::map<std::string, int> m = {{"yellow", 36}, {"pink", 141}, {"red", 1333}, {"blue", 84}, {"green", 1022}, {"black", 1330}};
    return m;
}
const std::map<std::string, int>& portals() {
    static const std::map<std::string, int> m = {
        {"cube", 12}, {"ship", 13}, {"ball", 47}, {"ufo", 111}, {"wave", 660}, {"robot", 745},
        {"spider", 1331}, {"swing", 1933}, {"mini", 101}, {"normal", 99},
        {"gravity_flip", 11}, {"gravity_normal", 10},
        {"speed_half", 200}, {"speed_1x", 201}, {"speed_2x", 202}, {"speed_3x", 203}, {"speed_4x", 1334},
    };
    return m;
}
std::string joinKeys(std::initializer_list<const char*> keys) {
    std::string s;
    for (auto* k : keys) { if (!s.empty()) s += ", "; s += k; }
    return s;
}

struct ObjDef { std::vector<std::string> positional; int id; bool hasId; };
const std::map<std::string, ObjDef>& objects() {
    static const std::map<std::string, ObjDef> m = {
        {"block", {{"x", "y"}, 1, true}},
        {"tile", {{"x", "y"}, 211, true}},
        {"text", {{"x", "y", "label"}, 914, true}},
        {"obj", {{"id", "x", "y"}, 0, false}},
        {"spike", {{"x", "y"}, 8, true}},
        {"pad", {{"x", "y", "kind"}, 0, false}},
        {"orb", {{"x", "y", "kind"}, 0, false}},
        {"portal", {{"x", "y", "kind"}, 0, false}},
        {"coin", {{"x", "y"}, 1329, true}},
        {"saw", {{"x", "y"}, 88, true}},
        {"collision_block", {{"x", "y"}, 1816, true}},
    };
    return m;
}
bool isObjectCall(const std::string& n) { return objects().count(n) > 0; }

const std::map<std::string, int>& modifiers() {
    static const std::map<std::string, int> m = {
        {"rot", 6}, {"rotation", 6}, {"scale", 32}, {"color", 21}, {"colour", 21}, {"detail", 22},
        {"flip_x", 4}, {"flip_y", 5}, {"layer", 20}, {"z", 24}, {"z_order", 25},
        {"parent", 34}, {"no_touch", 121}, {"blending", 0}, {"glow", 0},
    };
    return m;
}

const std::map<std::string, int>& easings() {
    static const std::map<std::string, int> m = {
        {"none", 0}, {"easeInOut", 1}, {"easeIn", 2}, {"easeOut", 3},
        {"elasticInOut", 4}, {"elasticIn", 5}, {"elasticOut", 6},
        {"bounceInOut", 7}, {"bounceIn", 8}, {"bounceOut", 9},
        {"expoInOut", 10}, {"expoIn", 11}, {"expoOut", 12},
        {"sineInOut", 13}, {"sineIn", 14}, {"sineOut", 15},
        {"backInOut", 16}, {"backIn", 17}, {"backOut", 18},
    };
    return m;
}

struct TrigDef {
    int id;
    std::vector<std::string> required;
    std::vector<std::pair<std::string, Value>> defaults;
};
const std::map<std::string, TrigDef>& triggers() {
    static const std::map<std::string, TrigDef> m = {
        {"move", {901, {"at", "group"}, {{"dx", Value::number(0)}, {"dy", Value::number(0)}, {"time", Value::number(0.5)}, {"ease", Value::text("none")}}}},
        {"alpha", {1007, {"at", "group"}, {{"opacity", Value::number(0)}, {"time", Value::number(0.5)}}}},
        {"pulse", {1006, {"at", "target"}, {{"color", Value::color("#FFFFFF")}, {"fadeIn", Value::number(0.0)}, {"hold", Value::number(0.2)}, {"fadeOut", Value::number(0.5)}}}},
        {"toggle", {1049, {"at", "group"}, {{"active", Value::boolean(true)}}}},
        {"rotate", {1346, {"at", "group"}, {{"deg", Value::number(90)}, {"time", Value::number(0.5)}}}},
        {"shake", {1520, {"at"}, {{"strength", Value::number(2)}, {"interval", Value::number(0.05)}, {"time", Value::number(0.5)}}}},
        {"color_trigger", {899, {"at", "channel", "color"}, {{"time", Value::number(0.5)}}}},
        {"colour_trigger", {899, {"at", "channel", "color"}, {{"time", Value::number(0.5)}}}},
        {"spawn", {1268, {"at", "group"}, {{"delay", Value::number(0)}}}},
        {"zoom", {1913, {"at"}, {{"scale", Value::number(1)}, {"time", Value::number(0.5)}}}},
        {"camera_zoom", {1913, {"at"}, {{"zoom", Value::number(1)}, {"scale", Value::number(1)}, {"time", Value::number(0.5)}}}},
        {"camera_static", {1914, {"at"}, {{"time", Value::number(0.5)}, {"exit", Value::boolean(false)}, {"instant", Value::boolean(false)}}}},
        {"hide_player", {1612, {"at"}, {}}},
        {"show_player", {1613, {"at"}, {}}},
        {"event", {3604, {"at", "on", "group"}, {{"player", Value::number(0)}}}},
        {"collision", {1815, {"at", "a", "target"}, {{"activate", Value::boolean(true)}, {"player1", Value::boolean(false)}, {"player2", Value::boolean(false)}, {"between_players", Value::boolean(false)}, {"on_exit", Value::boolean(false)}}}},
        {"instant_collision", {3609, {"at", "a"}, {{"player1", Value::boolean(false)}, {"player2", Value::boolean(false)}, {"between_players", Value::boolean(false)}}}},
        {"touch", {1595, {"at", "group"}, {{"hold", Value::boolean(false)}, {"toggle", Value::text("none")}}}},
        {"pickup", {1817, {"at", "item"}, {{"count", Value::number(1)}, {"override", Value::boolean(false)}}}},
        {"instant_count", {1811, {"at", "item", "target"}, {{"count", Value::number(0)}, {"cmp", Value::text("eq")}, {"activate", Value::boolean(true)}}}},
        {"item_edit", {3619, {"at", "item"}, {{"a", Value::number(0)}, {"b", Value::number(0)}, {"op", Value::text("add")}, {"assign", Value::text("eq")}, {"mod", Value::number(1)}}}},
        {"item_compare", {3620, {"at", "a"}, {{"b", Value::number(0)}, {"cmp", Value::text("eq")}, {"true", Value::number(0)}, {"false", Value::number(0)}}}},
    };
    return m;
}
bool isTriggerCall(const std::string& n) { return triggers().count(n) > 0 || n == "colour_trigger"; }

const std::map<std::string, int>& eventIds() {
    static const std::map<std::string, int> m = {
        {"jump_down", 69}, {"jump", 69}, {"jump_push", 69},
        {"jump_up", 70}, {"jump_release", 70},
        {"left_down", 71}, {"left", 71}, {"left_push", 71},
        {"left_up", 72}, {"left_release", 72},
        {"right_down", 73}, {"right", 73}, {"right_push", 73},
        {"right_up", 74}, {"right_release", 74},
    };
    return m;
}

const std::map<std::string, int>& instantCmps() {
    static const std::map<std::string, int> m = {{"eq", 0}, {"equals", 0}, {"gt", 1}, {"larger", 1}, {"lt", 2}, {"smaller", 2}};
    return m;
}

const std::map<std::string, int>& itemOps() {
    static const std::map<std::string, int> m = {
        {"eq", 0}, {"assign", 0}, {"set", 0},
        {"add", 1}, {"+", 1},
        {"sub", 2}, {"-", 2},
        {"mul", 3}, {"mult", 3}, {"*", 3},
        {"div", 4}, {"/", 4},
    };
    return m;
}

const std::map<std::string, int>& compareOps() {
    static const std::map<std::string, int> m = {
        {"eq", 0}, {"==", 0},
        {"gt", 1}, {">", 1},
        {"gte", 2}, {">=", 2},
        {"lt", 3}, {"<", 3},
        {"lte", 4}, {"<=", 4},
        {"neq", 5}, {"!=", 5},
    };
    return m;
}

const std::map<std::string, int>& channels() {
    static const std::map<std::string, int> m = {{"bg", 1000}, {"ground", 1001}, {"line", 1002}, {"obj", 1004}, {"object", 1004}};
    return m;
}
const std::map<std::string, int>& speeds() {
    static const std::map<std::string, int> m = {{"half", 1}, {"0.5x", 1}, {"slow", 1}, {"1x", 0}, {"normal", 0}, {"2x", 2}, {"3x", 3}, {"4x", 4}};
    return m;
}

// ---------------------------------------------------------------- interpreter

struct Placed {
    int id;
    double x, y;
    std::vector<std::pair<int, std::string>> props;
    std::vector<int> groups;
    bool trigger = false;
    std::string trigType;
    int trigGroup = 0;  // spawn target
    std::vector<int> spawnTargets;

    std::string toString() const {
        std::string s = "1," + intToStr(id) + ",2," + fmtNum(x) + ",3," + fmtNum(y);
        for (auto& kv : props) s += "," + intToStr(kv.first) + "," + kv.second;
        if (!groups.empty()) {
            s += ",57,";
            for (size_t i = 0; i < groups.size(); i++) { if (i) s += "."; s += intToStr(groups[i]); }
        }
        return s;
    }
};

struct Scope {
    std::map<std::string, Value> vars;
    std::shared_ptr<Scope> parent;
    explicit Scope(std::shared_ptr<Scope> p = nullptr) : parent(std::move(p)) {}
    Scope* lookup(const std::string& name) {
        Scope* s = this;
        while (s) {
            if (s->vars.count(name)) return s;
            s = s->parent.get();
        }
        return nullptr;
    }
};

struct Bound { Value v; int line; int col; };

class Compiler {
public:
    explicit Compiler(Program prog) : program_(std::move(prog)) {
        globals_ = std::make_shared<Scope>();
    }

    CompileResult compile() {
        if (program_.level) {
            levelName_ = program_.level->name;
            for (auto& p : program_.level->props) {
                levelProp(p);
                if (failed()) return errorResult();
            }
        }
        collectFunctions(program_.body);
        if (failed()) return errorResult();
        predeclareGroups(program_.body);
        if (failed()) return errorResult();
        predeclareItems(program_.body);
        if (failed()) return errorResult();
        predeclareBlockIds(program_.body);
        if (failed()) return errorResult();
        execBlock(program_.body, globals_);
        // a top-level return simply ends the program
        m_returning_ = false;
        if (failed()) return errorResult();
        markSpawned();
        return result();
    }

private:
    // Generous step budget so 100k–250k object for-loops (and chess engines
    // that place that many blocks) compile, while still stopping infinite loops.
    // long long keeps the counter safe on Android 32-bit, where long is 32-bit.
    static constexpr long long MAX_STEPS = 50000000;
    static constexpr int MAX_DEPTH = 64;
    static constexpr int MAX_EVAL_DEPTH = 64;

    Program program_;
    std::vector<Placed> objs_;
    std::map<std::string, StmtP> functions_;
    std::map<std::string, int> groupIds_;
    std::map<std::string, int> itemIds_;
    std::map<std::string, int> blockIds_;
    std::vector<int> groupStack_;
    std::shared_ptr<Scope> globals_;
    int groupContext_ = 0;
    int itemContext_ = 0;
    int groupDepth_ = 0;
    long long steps_ = 0;
    int depth_ = 0;
    int evalDepth_ = 0;
    int execDepth_ = 0;
    bool m_returning_ = false;
    Value m_returnValue_;

    std::string levelName_ = "GDC+ Level";
    int speed_ = 0;
    std::string bg_ = "#0A1628";
    std::string ground_ = "#102040";
    std::optional<std::string> line_;
    long long song_ = 0;
    bool platformer_ = false;
    bool twoPlayer_ = false;
    struct ChannelColor {
        std::string hex = "#FFFFFF";
        int alpha = 255;
        bool blending = false;
    };
    std::map<int, ChannelColor> channels_;
    std::map<std::string, int> autoColors_;
    int bgAlpha_ = 255;
    int groundAlpha_ = 255;
    int lineAlpha_ = 255;
    bool bgBlend_ = false;
    bool groundBlend_ = false;
    bool lineBlend_ = false;

    int groupId(const std::string& name, int line, int col) {
        auto it = groupIds_.find(name);
        if (it != groupIds_.end()) return it->second;
        if (groupIds_.size() >= 9999) {
            fail("too many groups", line, col);
            return 0;
        }
        int id = static_cast<int>(groupIds_.size()) + 1;
        groupIds_[name] = id;
        return id;
    }

    int blockId(const std::string& name, int line, int col) {
        auto it = blockIds_.find(name);
        if (it != blockIds_.end()) return it->second;
        if (blockIds_.size() >= 9999) {
            fail("too many collision block ids", line, col);
            return 0;
        }
        int id = static_cast<int>(blockIds_.size()) + 1;
        blockIds_[name] = id;
        return id;
    }

    int itemId(const std::string& name, int line, int col) {
        auto it = itemIds_.find(name);
        if (it != itemIds_.end()) return it->second;
        if (itemIds_.size() >= 9999) {
            fail("too many items", line, col);
            return 0;
        }
        int id = static_cast<int>(itemIds_.size()) + 1;
        itemIds_[name] = id;
        return id;
    }

    void predeclareGroups(const std::vector<StmtP>& body, int depth = 0) {
        if (failed()) return;
        if (depth > 64) {
            fail("groups are nested too deeply", 1, 1);
            return;
        }
        for (auto& st : body) {
            if (failed()) return;
            if (!st) continue;
            if (st->kind == SK::Group) {
                groupId(st->name, st->line, st->col);
                predeclareGroups(st->body, depth + 1);
            } else if (st->kind == SK::For || st->kind == SK::Fn) {
                predeclareGroups(st->body, depth + 1);
            } else if (st->kind == SK::If) {
                predeclareGroups(st->body, depth + 1);
                predeclareGroups(st->orelse, depth + 1);
            }
        }
    }

    void predeclareItems(const std::vector<StmtP>& body, int depth = 0) {
        if (failed()) return;
        if (depth > 64) {
            fail("items are nested too deeply", 1, 1);
            return;
        }
        for (auto& st : body) {
            if (failed()) return;
            if (!st) continue;
            if (st->kind == SK::Item) {
                itemId(st->name, st->line, st->col);
            } else if (st->kind == SK::Group || st->kind == SK::For || st->kind == SK::Fn) {
                predeclareItems(st->body, depth + 1);
            } else if (st->kind == SK::If) {
                predeclareItems(st->body, depth + 1);
                predeclareItems(st->orelse, depth + 1);
            }
        }
    }

    void predeclareBlockIds(const std::vector<StmtP>& body, int depth = 0) {
        if (failed()) return;
        if (depth > 64) {
            fail("block ids are nested too deeply", 1, 1);
            return;
        }
        for (auto& st : body) {
            if (failed()) return;
            if (!st) continue;
            if (st->kind == SK::BlockId) {
                if (blockIds_.count(st->name)) {
                    fail("collision block id " + pyRepr(st->name) + " is declared twice", st->line, st->col);
                    return;
                }
                blockId(st->name, st->line, st->col);
            } else if (st->kind == SK::Group || st->kind == SK::For || st->kind == SK::Fn) {
                predeclareBlockIds(st->body, depth + 1);
            } else if (st->kind == SK::If) {
                predeclareBlockIds(st->body, depth + 1);
                predeclareBlockIds(st->orelse, depth + 1);
            }
        }
    }

    void collectFunctions(const std::vector<StmtP>& body, int depth = 0) {
        if (failed()) return;
        if (depth > 64) {
            fail("functions are nested too deeply", 1, 1);
            return;
        }
        for (auto& st : body) {
            if (failed()) return;
            if (!st) continue;
            if (st->kind == SK::Fn) {
                if (functions_.count(st->name)) {
                    fail("function " + pyRepr(st->name) + " is defined twice", st->line, st->col);
                    return;
                }
                functions_[st->name] = st;
            } else if (st->kind == SK::Group || st->kind == SK::For) {
                collectFunctions(st->body, depth + 1);
            } else if (st->kind == SK::If) {
                collectFunctions(st->body, depth + 1);
                collectFunctions(st->orelse, depth + 1);
            }
        }
    }

    void levelProp(const LevelProp& p) {
        if (failed()) return;
        const std::string& key = p.key;
        Scope empty;
        Value v = eval(p.value, empty);
        if (failed()) return;
        if (key == "speed") {
            std::string s = lower(show(v));
            auto it = speeds().find(s);
            if (it != speeds().end()) {
                speed_ = it->second;
            } else if (v.type == VT::Num && (v.num == 0.5 || v.num == 1 || v.num == 2 || v.num == 3 || v.num == 4)) {
                std::string k = v.num == 0.5 ? "0.5x" : intToStr(static_cast<long long>(v.num)) + "x";
                speed_ = speeds().at(k);
            } else {
                fail("unknown speed " + pyRepr(show(v)) + "; use 0.5x, 1x, 2x, 3x or 4x", p.line, p.col);
            }
        } else if (key == "bg" || key == "ground" || key == "line") {
            ChannelColor c = asChannelColor(v, p.line, p.col, key);
            if (failed()) return;
            if (key == "bg") { bg_ = c.hex; bgAlpha_ = c.alpha; }
            else if (key == "ground") { ground_ = c.hex; groundAlpha_ = c.alpha; }
            else { line_ = c.hex; lineAlpha_ = c.alpha; }
        } else if (key == "song") {
            song_ = pyInt(asNumber(v, p.line, p.col, "song"));
        } else if ((key.rfind("color", 0) == 0 && key.size() > 5 && key.find_first_not_of("0123456789", 5) == std::string::npos) ||
                   (key.rfind("colour", 0) == 0 && key.size() > 6 && key.find_first_not_of("0123456789", 6) == std::string::npos)) {
            size_t digitsAt = key.rfind("colour", 0) == 0 ? 6 : 5;
            int cid = std::atoi(key.c_str() + digitsAt);
            if (cid < 1 || cid > 99) {
                fail("color channel must be color1..color99 or colour1..colour99", p.line, p.col);
                return;
            }
            ChannelColor c = asChannelColor(v, p.line, p.col, key);
            if (failed()) return;
            auto& slot = channels_[cid];
            slot.hex = c.hex;
            slot.alpha = c.alpha;
        } else if ((key.rfind("blend", 0) == 0 && key.size() > 5 && key.find_first_not_of("0123456789", 5) == std::string::npos) ||
                   (key.rfind("blending", 0) == 0 && key.size() > 8 && key.find_first_not_of("0123456789", 8) == std::string::npos)) {
            size_t digitsAt = key.rfind("blending", 0) == 0 ? 8 : 5;
            int cid = std::atoi(key.c_str() + digitsAt);
            if (cid < 1 || cid > 999) {
                fail("blend channel must be blend1..blend999", p.line, p.col);
                return;
            }
            channels_[cid].blending = asBool(v, p.line, p.col, key);
        } else if (key == "bg_blend" || key == "ground_blend" || key == "line_blend" ||
                   key == "bg_glow" || key == "ground_glow" || key == "line_glow") {
            bool on = asBool(v, p.line, p.col, key);
            if (failed()) return;
            if (key.rfind("bg", 0) == 0) bgBlend_ = on;
            else if (key.rfind("ground", 0) == 0) groundBlend_ = on;
            else lineBlend_ = on;
        } else if (key == "platformer") {
            platformer_ = asBool(v, p.line, p.col, "platformer");
        } else if (key == "two_player") {
            twoPlayer_ = asBool(v, p.line, p.col, "two_player");
        } else if (key == "name") {
            levelName_ = show(v);
        } else {
            fail("unknown level setting " + pyRepr(key) + "; use speed, bg, ground, line, song, platformer, two_player, color1..color99, colour1..colour99 or blend1..blend99", p.line, p.col);
        }
    }

    static long long pyInt(double v) {
        if (!fitsLongLong(v)) return 0;
        return static_cast<long long>(std::trunc(v));
    }

    double asNumber(const Value& v, int line, int col, const std::string& what) {
        if (failed()) return 0;
        if (v.type != VT::Num) {
            fail(what + " must be a number, got " + typeName(v) + " " + show(v), line, col);
            return 0;
        }
        if (!std::isfinite(v.num)) {
            fail(what + " must be a finite number", line, col);
            return 0;
        }
        return v.num;
    }

    ChannelColor asChannelColor(const Value& v, int line, int col, const std::string& what) {
        ChannelColor out;
        if (failed()) return out;
        std::string raw;
        if (v.type == VT::Color) raw = v.str;
        else if (v.type == VT::Str && !v.str.empty() && v.str[0] == '#') raw = v.str;
        else if (v.type == VT::Str && isNamedColor(v.str)) raw = namedColors().at(lower(v.str));
        else if (v.type == VT::Group && isNamedColor(v.str) && !groupIds_.count(v.str)) raw = namedColors().at(lower(v.str));
        else {
            fail(what + " must be a color like #FF2E63 or a named colour such as red, got " + show(v), line, col);
            return out;
        }
        std::string check = raw;
        if (!check.empty() && check[0] == '#') check.erase(check.begin());
        if (check.size() != 3 && check.size() != 4 && check.size() != 6 && check.size() != 8) {
            fail(what + " must be a color like #FF2E63, got " + show(v), line, col);
            return out;
        }
        for (char c : check) {
            if (!isHexDigit(c)) {
                fail(what + " must be a color like #FF2E63, got " + show(v), line, col);
                return out;
            }
        }
        int alpha = 255;
        out.hex = normalizeHexColor(raw, &alpha);
        out.alpha = alpha;
        return out;
    }

    std::string asColor(const Value& v, int line, int col, const std::string& what) {
        return asChannelColor(v, line, col, what).hex;
    }

    bool channelTaken(int cid) const {
        return channels_.count(cid) > 0;
    }

    int allocColorChannel(const ChannelColor& color, bool blending, int line, int col) {
        std::string key = color.hex + "/" + intToStr(color.alpha) + "/" + (blending ? "1" : "0");
        auto found = autoColors_.find(key);
        if (found != autoColors_.end()) return found->second;
        for (int cid = 1; cid <= 999; cid++) {
            if (channelTaken(cid)) continue;
            ChannelColor stored = color;
            stored.blending = blending;
            channels_[cid] = stored;
            autoColors_[key] = cid;
            return cid;
        }
        fail("no free colour channel left (GD channels 1..999 are full)", line, col);
        return 1;
    }

    int resolveObjectChannel(const Value& v, bool blending, int line, int col, const std::string& what) {
        if (failed()) return 0;
        if (v.type == VT::Num) {
            long long cid = pyInt(v.num);
            if (cid < 0 || cid > 9999) {
                fail(what + " channel must be between 0 and 9999", line, col);
                return 0;
            }
            if (blending && cid >= 1 && cid <= 999) channels_[static_cast<int>(cid)].blending = true;
            return static_cast<int>(cid);
        }
        ChannelColor color = asChannelColor(v, line, col, what);
        if (failed()) return 0;
        return allocColorChannel(color, blending, line, col);
    }

    bool asBool(const Value& v, int line, int col, const std::string& what) {
        if (failed()) return false;
        if (v.type == VT::Bool) return v.b;
        if (v.type == VT::Num) return v.num != 0;
        fail(what + " must be true or false, got " + show(v), line, col);
        return false;
    }

    int asGroup(const Value& v, int line, int col, const std::string& what = "group") {
        if (failed()) return 0;
        if (v.type == VT::Group) return groupId(v.str, line, col);
        if (v.type == VT::Item) return groupId(v.str, line, col);
        if (v.type == VT::Str && groupIds_.count(v.str)) return groupIds_[v.str];
        if (v.type == VT::Num) {
            long long gid = pyInt(v.num);
            if (gid < 0 || gid > 9999) {
                fail(what + " id must be between 0 and 9999", line, col);
                return 0;
            }
            return static_cast<int>(gid);
        }
        fail(what + " must be a group name such as g1, got " + typeName(v) + " " + show(v), line, col);
        return 0;
    }

    int asBlockId(const Value& v, int line, int col, const std::string& what = "block id") {
        if (failed()) return 0;
        if (v.type == VT::Num) {
            long long id = pyInt(v.num);
            if (id < 0 || id > 9999) {
                fail(what + " must be between 0 and 9999", line, col);
                return 0;
            }
            return static_cast<int>(id);
        }
        std::string name;
        if (v.type == VT::Str || v.type == VT::Group || v.type == VT::Item) name = v.str;
        if (!name.empty() && blockIds_.count(name)) return blockIds_[name];
        fail(what + " must be a declared blockid name or a number 0..9999, got " + typeName(v) + " " + show(v), line, col);
        return 0;
    }

    int asItem(const Value& v, int line, int col, const std::string& what = "item") {
        if (failed()) return 0;
        if (v.type == VT::Item) return itemId(v.str, line, col);
        if (v.type == VT::Group && itemIds_.count(v.str)) return itemIds_[v.str];
        if (v.type == VT::Str && itemIds_.count(v.str)) return itemIds_[v.str];
        if (v.type == VT::Num) {
            long long iid = pyInt(v.num);
            if (iid < 1 || iid > 9999) {
                fail(what + " id must be between 1 and 9999", line, col);
                return 0;
            }
            return static_cast<int>(iid);
        }
        fail(what + " must be an item name such as cursor, got " + typeName(v) + " " + show(v), line, col);
        return 0;
    }

    void tick(int line, int col) {
        if (failed()) return;
        steps_++;
        if (steps_ > MAX_STEPS) fail("the program ran too long (possible infinite loop)", line, col);
    }

    void execBlock(const std::vector<StmtP>& body, std::shared_ptr<Scope> scope) {
        for (auto& st : body) {
            if (failed() || m_returning_) return;
            execStmt(st, scope);
        }
    }

    void execStmt(const StmtP& st, std::shared_ptr<Scope> scope) {
        if (!st || failed() || m_returning_) return;
        if (execDepth_ >= MAX_EVAL_DEPTH) {
            fail("statements are nested too deeply", st->line, st->col);
            return;
        }
        struct ExecGuard {
            int& depth;
            explicit ExecGuard(int& d) : depth(d) { ++depth; }
            ~ExecGuard() { --depth; }
        } guard(execDepth_);
        tick(st->line, st->col);
        if (failed()) return;
        switch (st->kind) {
            case SK::Let:
                scope->vars[st->name] = eval(st->expr, *scope);
                break;
            case SK::Assign: {
                Scope* owner = scope->lookup(st->name);
                if (!owner) {
                    fail("unknown variable " + pyRepr(st->name) + "; declare it first with 'let " + st->name + " = ...;'", st->line, st->col);
                    return;
                }
                owner->vars[st->name] = eval(st->expr, *scope);
                break;
            }
            case SK::Call:
                if (st->call && st->call->call) evalCall(*st->call->call, *scope);
                break;
            case SK::For: {
                double a = asNumber(eval(st->start, *scope), st->line, st->col, "range start");
                if (failed()) return;
                double b = asNumber(eval(st->end, *scope), st->line, st->col, "range end");
                if (failed()) return;
                long long i = pyInt(a);
                long long stop = pyInt(b);
                long long step = stop >= i ? 1 : -1;
                while ((step == 1 && i < stop) || (step == -1 && i > stop)) {
                    if (failed() || m_returning_) return;
                    tick(st->line, st->col);
                    if (failed()) return;
                    auto loop = std::make_shared<Scope>(scope);
                    loop->vars[st->name] = Value::number(static_cast<double>(i));
                    execBlock(st->body, loop);
                    i += step;
                }
                break;
            }
            case SK::Fn:
                break;
            case SK::Item:
                itemId(st->name, st->line, st->col);
                break;
            case SK::BlockId:
                blockId(st->name, st->line, st->col);
                break;
            case SK::Group: {
                int gid = groupId(st->name, st->line, st->col);
                if (failed()) return;
                groupStack_.push_back(gid);
                groupDepth_++;
                execBlock(st->body, std::make_shared<Scope>(scope));
                groupDepth_--;
                groupStack_.pop_back();
                break;
            }
            case SK::If: {
                Value cond = eval(st->cond, *scope);
                if (failed()) return;
                if (truthy(cond)) execBlock(st->body, std::make_shared<Scope>(scope));
                else execBlock(st->orelse, std::make_shared<Scope>(scope));
                break;
            }
            case SK::Return: {
                Value value = st->expr ? eval(st->expr, *scope) : Value::none();
                if (failed()) return;
                m_returning_ = true;
                m_returnValue_ = value;
                break;
            }
        }
    }

    static bool truthy(const Value& v) {
        if (v.type == VT::Bool) return v.b;
        if (v.type == VT::Num) return v.num != 0;
        return v.type != VT::None;
    }

    Value eval(const ExprP& e, Scope& scope) {
        if (failed()) return Value::none();
        if (!e) {
            fail("internal: missing expression", 1, 1);
            return Value::none();
        }
        if (evalDepth_ >= MAX_EVAL_DEPTH) {
            fail("expression is nested too deeply", e->line, e->col);
            return Value::none();
        }
        struct EvalGuard {
            int& depth;
            explicit EvalGuard(int& d) : depth(d) { ++depth; }
            ~EvalGuard() { --depth; }
        } guard(evalDepth_);
        switch (e->kind) {
            case EK::Num: return Value::number(e->num);
            case EK::Str: return Value::text(e->str);
            case EK::Color: return Value::color(e->str);
            case EK::Bool: return Value::boolean(e->b);
            case EK::Var: {
                Scope* owner = scope.lookup(e->str);
                if (owner) return owner->vars[e->str];
                if (itemContext_ && itemIds_.count(e->str)) return Value::item(e->str);
                if (groupIds_.count(e->str)) return Value::group(e->str);
                if (itemIds_.count(e->str)) return Value::item(e->str);
                if (blockIds_.count(e->str)) return Value::number(blockIds_[e->str]);
                if (pads().count(e->str) || orbs().count(e->str) || portals().count(e->str) || easings().count(e->str) ||
                    channels().count(e->str) || speeds().count(e->str) || eventIds().count(e->str) ||
                    instantCmps().count(e->str) || itemOps().count(e->str) || compareOps().count(e->str)) {
                    return Value::text(e->str);
                }
                if (isNamedColor(e->str) && !groupContext_ && !itemContext_) {
                    return Value::color(namedColors().at(lower(e->str)));
                }
                if (itemContext_) return Value::item(e->str);
                if (groupContext_) return Value::group(e->str);
                fail("unknown name " + pyRepr(e->str), e->line, e->col);
                return Value::none();
            }
            case EK::Unary: {
                Value v = eval(e->left, scope);
                if (failed()) return Value::none();
                if (e->op == "-") return Value::number(-asNumber(v, e->line, e->col, "operand of '-'"));
                return Value::boolean(!truthy(v));
            }
            case EK::Binary: return evalBinary(e, scope);
            case EK::Call: return evalCall(*e, scope);
        }
        fail("internal: unknown expression", e->line, e->col);
        return Value::none();
    }

    Value evalBinary(const ExprP& e, Scope& scope) {
        if (failed()) return Value::none();
        const std::string& op = e->op;
        if (op == "&&") {
            Value left = eval(e->left, scope);
            if (failed()) return Value::none();
            if (!truthy(left)) return Value::boolean(false);
            Value right = eval(e->right, scope);
            if (failed()) return Value::none();
            return Value::boolean(truthy(right));
        }
        if (op == "||") {
            Value left = eval(e->left, scope);
            if (failed()) return Value::none();
            if (truthy(left)) return Value::boolean(true);
            Value right = eval(e->right, scope);
            if (failed()) return Value::none();
            return Value::boolean(truthy(right));
        }
        Value l = eval(e->left, scope);
        if (failed()) return Value::none();
        Value r = eval(e->right, scope);
        if (failed()) return Value::none();
        if (op == "==" || op == "!=") {
            bool eq = false;
            if (typeName(l) == typeName(r)) {
                switch (l.type) {
                    case VT::Num: eq = l.num == r.num; break;
                    case VT::Bool: eq = l.b == r.b; break;
                    case VT::None: eq = true; break;
                    default: eq = l.str == r.str; break;
                }
            }
            return Value::boolean(op == "==" ? eq : !eq);
        }
        double ln = asNumber(l, e->line, e->col, "left side of '" + op + "'");
        if (failed()) return Value::none();
        double rn = asNumber(r, e->line, e->col, "right side of '" + op + "'");
        if (failed()) return Value::none();
        if (op == "+") return Value::number(ln + rn);
        if (op == "-") return Value::number(ln - rn);
        if (op == "*") return Value::number(ln * rn);
        if (op == "/") {
            if (rn == 0) {
                fail("division by zero", e->line, e->col);
                return Value::none();
            }
            return Value::number(ln / rn);
        }
        if (op == "%") {
            if (rn == 0) {
                fail("modulo by zero", e->line, e->col);
                return Value::none();
            }
            double res = std::fmod(std::fabs(ln), std::fabs(rn));
            return Value::number(ln < 0 ? -res : res);
        }
        if (op == "<") return Value::boolean(ln < rn);
        if (op == ">") return Value::boolean(ln > rn);
        if (op == "<=") return Value::boolean(ln <= rn);
        if (op == ">=") return Value::boolean(ln >= rn);
        fail("unknown operator " + op, e->line, e->col);
        return Value::none();
    }

    Value evalArg(const ExprP& expr, Scope& scope, const std::optional<std::string>& name, const std::string& callName = "") {
        bool collisionCall = callName == "collision" || callName == "instant_collision";
        bool asItemArg = name && (*name == "item" || ((*name == "a" || *name == "b") && !collisionCall));
        bool asGroupArg = name && (*name == "group" || *name == "groups" || *name == "target" || *name == "kind" ||
                                   *name == "ease" || *name == "channel" || *name == "on" || *name == "cmp" ||
                                   *name == "op" || *name == "assign" || *name == "true" || *name == "false" ||
                                   *name == "to" || *name == "center" || *name == "toggle");
        if (name && (*name == "color" || *name == "colour" || *name == "detail")) asGroupArg = false;
        if (name && *name == "target") {
            asGroupArg = true;
        }
        if (asItemArg) itemContext_++;
        if (asGroupArg) groupContext_++;
        Value v = eval(expr, scope);
        if (asItemArg) itemContext_--;
        if (asGroupArg) groupContext_--;
        return v;
    }

    std::map<std::string, Bound> bindArgs(const Expr& call, const std::vector<std::string>& positional, Scope& scope) {
        std::map<std::string, Bound> out;
        size_t posIndex = 0;
        bool seenNamed = false;
        for (auto& a : call.args) {
            if (failed()) return out;
            if (!a.name) {
                if (seenNamed) {
                    fail("positional arguments must come before named ones", a.line, a.col);
                    return out;
                }
                if (posIndex >= positional.size()) {
                    fail(call.str + "() takes " + intToStr(static_cast<long long>(positional.size())) + " positional argument(s)", a.line, a.col);
                    return out;
                }
                const std::string& pname = positional[posIndex];
                out[pname] = Bound{evalArg(a.value, scope, pname, call.str), a.line, a.col};
                posIndex++;
            } else {
                seenNamed = true;
                std::string argName = canonicalColorArg(*a.name);
                if (out.count(argName) || out.count(*a.name)) {
                    fail("argument " + pyRepr(*a.name) + " given twice", a.line, a.col);
                    return out;
                }
                out[argName] = Bound{evalArg(a.value, scope, argName, call.str), a.line, a.col};
            }
        }
        return out;
    }

    Value evalCall(const Expr& call, Scope& scope) {
        if (failed()) return Value::none();
        const std::string& name = call.str;
        if (isObjectCall(name)) { placeObject(call, scope); return Value::none(); }
        if (isTriggerCall(name)) { placeTrigger(call, scope); return Value::none(); }
        static const std::map<std::string, int> math = {{"abs", 1}, {"floor", 1}, {"ceil", 1}, {"round", 1}, {"sqrt", 1}, {"min", 2}, {"max", 2}};
        auto mit = math.find(name);
        if (mit != math.end()) {
            int arity = mit->second;
            bool named = false;
            for (auto& a : call.args) if (a.name) named = true;
            if (static_cast<int>(call.args.size()) != arity || named) {
                fail(name + "() takes " + intToStr(arity) + " number argument(s)", call.line, call.col);
                return Value::none();
            }
            std::vector<double> vals;
            for (auto& a : call.args) {
                vals.push_back(asNumber(eval(a.value, scope), a.line, a.col, name + "() argument"));
                if (failed()) return Value::none();
            }
            if (name == "sqrt" && vals[0] < 0) {
                fail("sqrt() of a negative number", call.line, call.col);
                return Value::none();
            }
            double a = vals[0];
            if (name == "abs") return Value::number(std::fabs(a));
            if (name == "floor") return Value::number(std::floor(a));
            if (name == "ceil") return Value::number(std::ceil(a));
            if (name == "round") return Value::number(a >= 0 ? std::floor(a + 0.5) : -std::floor(-a + 0.5));
            if (name == "sqrt") return Value::number(std::sqrt(a));
            if (name == "min") return Value::number(vals[1] < a ? vals[1] : a);
            if (name == "max") return Value::number(vals[1] > a ? vals[1] : a);
        }
        auto fit = functions_.find(name);
        if (fit != functions_.end()) {
            StmtP fn = fit->second;
            for (auto& a : call.args) {
                if (a.name) {
                    fail("user functions take positional arguments only", call.line, call.col);
                    return Value::none();
                }
            }
            if (call.args.size() != fn->params.size()) {
                fail(name + "() expects " + intToStr(static_cast<long long>(fn->params.size())) + " argument(s) but got " +
                     intToStr(static_cast<long long>(call.args.size())), call.line, call.col);
                return Value::none();
            }
            std::vector<Value> vals;
            for (auto& a : call.args) {
                vals.push_back(eval(a.value, scope));
                if (failed()) return Value::none();
            }
            if (depth_ >= MAX_DEPTH) {
                fail("functions are nested too deeply (infinite recursion?)", call.line, call.col);
                return Value::none();
            }
            auto local = std::make_shared<Scope>(globals_);
            for (size_t i = 0; i < fn->params.size(); i++) local->vars[fn->params[i]] = vals[i];
            depth_++;
            bool savedReturning = m_returning_;
            Value savedReturn = m_returnValue_;
            m_returning_ = false;
            m_returnValue_ = Value::none();
            execBlock(fn->body, local);
            depth_--;
            Value result = Value::none();
            if (!failed() && m_returning_) result = m_returnValue_;
            m_returning_ = savedReturning;
            m_returnValue_ = savedReturn;
            return result;
        }
        fail("unknown function or object " + pyRepr(name), call.line, call.col);
        return Value::none();
    }

    std::vector<int> currentGroups() {
        std::vector<int> out;
        for (int g : groupStack_) {
            if (std::find(out.begin(), out.end(), g) == out.end()) out.push_back(g);
        }
        return out;
    }

    void placeObject(const Expr& call, Scope& scope) {
        if (failed()) return;
        const ObjDef& def = objects().at(call.str);
        const auto& positional = def.positional;
        auto bound = bindArgs(call, positional, scope);
        if (failed()) return;
        for (auto& p : positional) {
            if (!bound.count(p) && !(p == "kind" && (call.str == "pad" || call.str == "orb"))) {
                fail(call.str + "() is missing argument " + pyRepr(p), call.line, call.col);
                return;
            }
        }
        double gx = asNumber(bound["x"].v, bound["x"].line, bound["x"].col, "x");
        if (failed()) return;
        double gy = asNumber(bound["y"].v, bound["y"].line, bound["y"].col, "y");
        if (failed()) return;
        if (!std::isfinite(gx * GRID + 15) || !std::isfinite(gy * GRID + 15)) {
            fail(call.str + "() coordinates are too large", call.line, call.col);
            return;
        }
        int oid = def.id;
        if (call.str == "obj") {
            long long rawId = pyInt(asNumber(bound["id"].v, bound["id"].line, bound["id"].col, "id"));
            if (failed()) return;
            if (rawId < 1 || rawId > INT_MAX) {
                fail("obj() id must be a positive Geometry Dash object ID", bound["id"].line, bound["id"].col);
                return;
            }
            oid = static_cast<int>(rawId);
        }
        std::string variant;
        if (std::find(positional.begin(), positional.end(), "kind") != positional.end()) {
            Value kv;
            int kl, kc;
            if (bound.count("kind")) { kv = bound["kind"].v; kl = bound["kind"].line; kc = bound["kind"].col; }
            else if (call.str == "pad" || call.str == "orb") { kv = Value::text("yellow"); kl = call.line; kc = call.col; }
            else {
                fail("portal() needs a type, e.g. portal(5, 1, ship)", call.line, call.col);
                return;
            }
            if (kv.type == VT::Group) kv = Value::text(kv.str);
            if (kv.type != VT::Str) {
                fail(call.str + " type must be a name, got " + show(kv), kl, kc);
                return;
            }
            const auto& table = call.str == "pad" ? pads() : call.str == "orb" ? orbs() : portals();
            auto it = table.find(kv.str);
            if (it == table.end()) {
                fail("unknown " + call.str + " type " + pyRepr(kv.str) + "; use one of " + (call.str == "pad" ? joinKeys({"yellow", "pink", "red", "blue"}) : call.str == "orb" ? joinKeys({"yellow", "pink", "red", "blue", "green", "black"}) : joinKeys({"cube", "ship", "ball", "ufo", "wave", "robot", "spider", "swing", "mini", "normal", "gravity_flip", "gravity_normal", "speed_half", "speed_1x", "speed_2x", "speed_3x", "speed_4x"})), kl, kc);
                return;
            }
            variant = kv.str;
            oid = it->second;
        }
        std::vector<int> groups = currentGroups();
        std::vector<std::pair<int, std::string>> props;
        if (call.str == "collision_block") {
            if (!bound.count("id")) {
                fail("collision_block() is missing argument 'id'", call.line, call.col);
                return;
            }
            int bid = asBlockId(bound["id"].v, bound["id"].line, bound["id"].col, "collision_block id");
            if (failed()) return;
            props.push_back({80, intToStr(bid)});
            bool dynamic = false;
            if (bound.count("dynamic")) dynamic = asBool(bound["dynamic"].v, bound["dynamic"].line, bound["dynamic"].col, "dynamic");
            if (failed()) return;
            if (dynamic) props.push_back({94, "1"});
        }
        bool blending = false;
        if (bound.count("blending")) blending = asBool(bound["blending"].v, bound["blending"].line, bound["blending"].col, "blending");
        if (!blending && bound.count("glow")) blending = asBool(bound["glow"].v, bound["glow"].line, bound["glow"].col, "glow");
        if (failed()) return;
        for (auto& a : call.args) {
            if (failed()) return;
            if (!a.name || std::find(positional.begin(), positional.end(), *a.name) != positional.end()) continue;
            std::string argName = canonicalColorArg(*a.name);
            const Bound& bd = bound.count(argName) ? bound[argName] : bound[*a.name];
            const Value& v = bd.v;
            int l = bd.line, c = bd.col;
            if (*a.name == "group" || *a.name == "groups") {
                int gid = asGroup(v, l, c);
                if (failed()) return;
                if (std::find(groups.begin(), groups.end(), gid) == groups.end()) groups.push_back(gid);
                continue;
            }
            if (call.str == "collision_block" && (*a.name == "id" || *a.name == "dynamic")) continue;
            if (*a.name == "blending" || *a.name == "glow") continue;
            if (*a.name == "opacity") {
                fail("opacity is not a per-object Geometry Dash property; use #RRGGBBAA or #RGBA on color/detail so the compiler writes channel opacity", l, c);
                return;
            }
            auto mit = modifiers().find(*a.name);
            if (mit == modifiers().end()) {
                fail("unknown modifier " + pyRepr(*a.name) + " on " + call.str + "(); use rot, scale, group, color, colour, detail, blending, glow, flip_x, flip_y, layer, z, z_order, parent or no_touch", l, c);
                return;
            }
            int key = mit->second;
            if (*a.name == "flip_x" || *a.name == "flip_y" || *a.name == "no_touch" || *a.name == "parent") {
                props.push_back({key, asBool(v, l, c, *a.name) ? "1" : "0"});
            } else if (argName == "color" || *a.name == "detail") {
                int cid = resolveObjectChannel(v, blending && argName == "color", l, c, *a.name);
                if (failed()) return;
                props.push_back({key, intToStr(cid)});
            } else if (*a.name == "layer" || *a.name == "z" || *a.name == "z_order") {
                props.push_back({key, intToStr(pyInt(asNumber(v, l, c, *a.name)))});
            } else {
                props.push_back({key, fmtNum(asNumber(v, l, c, *a.name))});
            }
            if (failed()) return;
        }
        if (blending && !bound.count("color") && !bound.count("colour")) {
            // blending with the default channel still marks channel 1 as blended
            channels_[1].blending = true;
        }
        if (call.str == "text") {
            const Bound& lb = bound["label"];
            if (lb.v.type != VT::Str) {
                fail("text() label must be a string, got " + show(lb.v), lb.line, lb.col);
                return;
            }
            props.push_back({31, gdBase64(lb.v.str)});
        }
        Placed p;
        p.id = oid; p.x = gx * GRID + 15; p.y = gy * GRID + 15; p.props = props; p.groups = groups;
        objs_.push_back(p);
    }

    void placeTrigger(const Expr& call, Scope& scope) {
        if (failed()) return;
        const std::string trigName = canonicalTriggerName(call.str);
        const TrigDef& def = triggers().at(trigName);
        std::vector<std::string> positional = {"at"};
        auto bound = bindArgs(call, positional, scope);
        if (failed()) return;
        std::set<std::string> allowed(def.required.begin(), def.required.end());
        for (auto& d : def.defaults) allowed.insert(d.first);
        allowed.insert("y"); allowed.insert("group"); allowed.insert("spawn"); allowed.insert("touch"); allowed.insert("multi");
        if (trigName == "move") { allowed.insert("to"); allowed.insert("center"); }
        if (trigName == "camera_static") allowed.insert("target");
        if (trigName == "item_edit") allowed.insert("target");
        if (trigName == "collision" || trigName == "instant_collision") allowed.insert("b");
        if (trigName == "instant_collision") { allowed.insert("true"); allowed.insert("false"); }
        for (auto& kv : bound) {
            if (!allowed.count(kv.first)) {
                fail("unknown argument " + pyRepr(kv.first) + " for " + call.str + "()", kv.second.line, kv.second.col);
                return;
            }
        }
        for (auto& r : def.required) {
            if (!bound.count(r) && !(call.str == "item_edit" && r == "item" && bound.count("target"))) {
                fail(call.str + "() is missing argument " + pyRepr(r), call.line, call.col);
                return;
            }
        }
        auto num = [&](const std::string& k) {
            if (failed()) return 0.0;
            auto it = bound.find(k);
            if (it != bound.end()) return asNumber(it->second.v, it->second.line, it->second.col, trigName + "() " + k);
            for (auto& d : def.defaults) if (d.first == k) return asNumber(d.second, call.line, call.col, trigName + "() " + k);
            fail("internal: missing default " + k, call.line, call.col);
            return 0.0;
        };
        auto valueOr = [&](const std::string& k) -> Value {
            auto it = bound.find(k);
            if (it != bound.end()) return it->second.v;
            for (auto& d : def.defaults) if (d.first == k) return d.second;
            return Value::none();
        };

        double at = num("at");
        if (failed()) return;
        double gy = bound.count("y") ? num("y") : TRIGGER_GRID_Y;
        if (failed()) return;
        if (!std::isfinite(at * GRID + 15) || !std::isfinite(gy * GRID + 15)) {
            fail(call.str + "() coordinates are too large", call.line, call.col);
            return;
        }
        std::vector<std::pair<int, std::string>> props;
        std::vector<int> groups = currentGroups();
        Placed p;
        p.trigger = true;
        p.trigType = trigName;
        const std::string& nm = trigName;

        auto namedOp = [&](const std::string& key, const std::map<std::string, int>& table, const std::string& what) {
            if (failed()) return 0;
            Value v = valueOr(key);
            if (v.type == VT::Group) v = Value::text(v.str);
            if (v.type == VT::Item) v = Value::text(v.str);
            if (v.type == VT::Str) {
                auto it = table.find(v.str);
                if (it == table.end()) {
                    fail("unknown " + what + " " + pyRepr(v.str), call.line, call.col);
                    return 0;
                }
                return it->second;
            }
            return static_cast<int>(pyInt(asNumber(v, call.line, call.col, what)));
        };
        auto asItemOrZero = [&](const std::string& key) {
            if (failed()) return 0;
            auto it = bound.find(key);
            if (it == bound.end()) {
                for (auto& d : def.defaults) if (d.first == key) {
                    if (d.second.type == VT::Num) return 0;
                }
                return 0;
            }
            if (it->second.v.type == VT::Num && it->second.v.num == 0) return 0;
            return asItem(it->second.v, it->second.line, it->second.col, call.str + "() " + key);
        };
        auto asGroupOrZero = [&](const std::string& key) {
            if (failed()) return 0;
            auto it = bound.find(key);
            if (it == bound.end()) return 0;
            if (it->second.v.type == VT::Num && it->second.v.num == 0) return 0;
            return asGroup(it->second.v, it->second.line, it->second.col, call.str + "() " + key);
        };

        if (nm == "move") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            double t = num("time");
            if (failed()) return;
            Value easeV = valueOr("ease");
            int ease;
            if (easeV.type == VT::Str) {
                auto it = easings().find(easeV.str);
                if (it == easings().end()) {
                    fail("unknown easing " + pyRepr(easeV.str) + "; use one of " + joinKeys({"none", "easeInOut", "easeIn", "easeOut", "elasticInOut", "elasticIn", "elasticOut", "bounceInOut", "bounceIn", "bounceOut", "expoInOut", "expoIn", "expoOut", "sineInOut", "sineIn", "sineOut", "backInOut", "backIn", "backOut"}), call.line, call.col);
                    return;
                }
                ease = it->second;
            } else {
                ease = static_cast<int>(pyInt(asNumber(easeV, call.line, call.col, "ease")));
            }
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            if (bound.count("to")) {
                int dest = asGroup(bound["to"].v, bound["to"].line, bound["to"].col, "move target");
                int center = bound.count("center") ? asGroup(bound["center"].v, bound["center"].line, bound["center"].col, "move center") : g;
                if (failed()) return;
                props.push_back({100, "1"});
                props.push_back({71, intToStr(dest)});
                props.push_back({395, intToStr(center)});
                props.push_back({101, "0"});
            } else {
                double dx = num("dx"), dy = num("dy");
                if (failed()) return;
                props.push_back({28, fmtNum(dx * GRID)});
                props.push_back({29, fmtNum(dy * GRID)});
            }
            props.push_back({10, fmtNum(t)});
            if (ease) props.push_back({30, intToStr(ease)});
        } else if (nm == "alpha") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            double op = num("opacity"), t = num("time");
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            props.push_back({35, fmtNum(op)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "pulse") {
            const Bound& tb = bound["target"];
            int target, ttype;
            if (tb.v.type == VT::Str && (tb.v.str == "bg" || tb.v.str == "ground")) {
                target = channels().at(tb.v.str); ttype = 0;
            } else if (tb.v.type == VT::Num) {
                target = static_cast<int>(pyInt(tb.v.num)); ttype = 0;
            } else {
                target = asGroup(tb.v, tb.line, tb.col, "pulse target"); ttype = 1;
            }
            if (failed()) return;
            std::string col = asColor(valueOr("color"), call.line, call.col, "pulse color");
            if (failed()) return;
            int r, g, b; rgbOf(col, r, g, b);
            double fi = num("fadeIn"), hold = num("hold"), fo = num("fadeOut");
            if (failed()) return;
            props.push_back({7, intToStr(r)});
            props.push_back({8, intToStr(g)});
            props.push_back({9, intToStr(b)});
            props.push_back({45, fmtNum(fi)});
            props.push_back({46, fmtNum(hold)});
            props.push_back({47, fmtNum(fo)});
            props.push_back({51, intToStr(target)});
            if (ttype) props.push_back({52, "1"});
        } else if (nm == "toggle") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            bool active = asBool(valueOr("active"), call.line, call.col, "active");
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            props.push_back({56, active ? "1" : "0"});
        } else if (nm == "rotate") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            double deg = num("deg"), t = num("time");
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            props.push_back({68, fmtNum(deg)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "shake") {
            double s = num("strength"), iv = num("interval"), t = num("time");
            if (failed()) return;
            props.push_back({75, fmtNum(s)});
            props.push_back({84, fmtNum(iv)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "color_trigger") {
            const Bound& cb = bound["channel"];
            int ch;
            if (cb.v.type == VT::Str || cb.v.type == VT::Group) {
                std::string cname = cb.v.str;
                auto it = channels().find(cname);
                if (it != channels().end()) {
                    ch = it->second;
                } else if ((cname.rfind("color", 0) == 0 && cname.size() > 5 && cname.find_first_not_of("0123456789", 5) == std::string::npos) ||
                           (cname.rfind("colour", 0) == 0 && cname.size() > 6 && cname.find_first_not_of("0123456789", 6) == std::string::npos)) {
                    size_t digitsAt = cname.rfind("colour", 0) == 0 ? 6 : 5;
                    ch = std::atoi(cname.c_str() + digitsAt);
                    if (ch < 1 || ch > 999) {
                        fail("color channel must be color1..color999 or colour1..colour999", cb.line, cb.col);
                        return;
                    }
                } else {
                    fail("unknown color channel " + pyRepr(cname) + "; use bg, ground, line, color1 or a channel number", cb.line, cb.col);
                    return;
                }
            } else {
                ch = static_cast<int>(pyInt(asNumber(cb.v, cb.line, cb.col, "channel")));
            }
            if (failed()) return;
            std::string col = asColor(bound["color"].v, bound["color"].line, bound["color"].col, "color");
            if (failed()) return;
            int r, g, b; rgbOf(col, r, g, b);
            double t = num("time");
            if (failed()) return;
            props.push_back({23, intToStr(ch)});
            props.push_back({7, intToStr(r)});
            props.push_back({8, intToStr(g)});
            props.push_back({9, intToStr(b)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "spawn") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            double d = num("delay");
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            props.push_back({63, fmtNum(d)});
            p.trigGroup = g;
            p.spawnTargets.push_back(g);
        } else if (nm == "zoom") {
            double s = num("scale"), t = num("time");
            if (failed()) return;
            props.push_back({371, fmtNum(s)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "camera_zoom") {
            double s = bound.count("scale") ? num("scale") : num("zoom"), t = num("time");
            if (failed()) return;
            props.push_back({371, fmtNum(s)});
            props.push_back({10, fmtNum(t)});
        } else if (nm == "camera_static") {
            double t = num("time");
            if (failed()) return;
            props.push_back({10, fmtNum(t)});
            if (asBool(valueOr("exit"), call.line, call.col, "exit")) {
                if (failed()) return;
                props.push_back({110, "1"});
                if (asBool(valueOr("instant"), call.line, call.col, "instant")) props.push_back({465, "1"});
                if (failed()) return;
            } else {
                if (failed()) return;
                if (!bound.count("target")) {
                    fail("camera_static() is missing argument 'target'", call.line, call.col);
                    return;
                }
                int g = asGroup(bound["target"].v, bound["target"].line, bound["target"].col, "camera target");
                if (failed()) return;
                props.push_back({71, intToStr(g)});
            }
        } else if (nm == "hide_player" || nm == "show_player") {
            // IDs 1612 / 1613 need no extra keys
        } else if (nm == "event") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            int ev = namedOp("on", eventIds(), "event");
            int player = static_cast<int>(pyInt(asNumber(valueOr("player"), call.line, call.col, "event player")));
            if (failed()) return;
            if (player < 0 || player > 2) {
                fail("event() player must be 0 (both), 1 (player 1) or 2 (player 2)", call.line, call.col);
                return;
            }
            props.push_back({51, intToStr(g)});
            props.push_back({430, intToStr(ev)});
            if (player) props.push_back({525, intToStr(player)});
            p.spawnTargets.push_back(g);
        } else if (nm == "collision" || nm == "instant_collision") {
            bool p1 = asBool(valueOr("player1"), call.line, call.col, "player1");
            bool p2 = asBool(valueOr("player2"), call.line, call.col, "player2");
            bool pp = asBool(valueOr("between_players"), call.line, call.col, "between_players");
            if (failed()) return;
            int blockA = asBlockId(bound["a"].v, bound["a"].line, bound["a"].col, nm + " a");
            if (failed()) return;
            int blockB = 0;
            bool haveB = bound.count("b") > 0;
            if (!haveB && !p1 && !p2 && !pp) {
                fail(nm + "() is missing argument 'b' (or set player1/player2/between_players)", call.line, call.col);
                return;
            }
            if (haveB) {
                blockB = asBlockId(bound["b"].v, bound["b"].line, bound["b"].col, nm + " b");
                if (failed()) return;
            }
            props.push_back({80, intToStr(blockA)});
            if (haveB) props.push_back({95, intToStr(blockB)});
            if (p1) props.push_back({138, "1"});
            if (p2) props.push_back({200, "1"});
            if (pp) props.push_back({201, "1"});
            if (nm == "collision") {
                int target = asGroup(bound["target"].v, bound["target"].line, bound["target"].col, "collision target");
                bool activate = asBool(valueOr("activate"), call.line, call.col, "activate");
                bool onExit = asBool(valueOr("on_exit"), call.line, call.col, "on_exit");
                if (failed()) return;
                props.push_back({51, intToStr(target)});
                props.push_back({56, activate ? "1" : "0"});
                if (onExit) props.push_back({93, "1"});
                p.spawnTargets.push_back(target);
            } else {
                if (bound.count("true")) {
                    int t = asGroup(bound["true"].v, bound["true"].line, bound["true"].col, "instant_collision true");
                    if (failed()) return;
                    if (t) { props.push_back({51, intToStr(t)}); p.spawnTargets.push_back(t); }
                }
                if (bound.count("false")) {
                    int f = asGroup(bound["false"].v, bound["false"].line, bound["false"].col, "instant_collision false");
                    if (failed()) return;
                    if (f) { props.push_back({71, intToStr(f)}); p.spawnTargets.push_back(f); }
                }
            }
        } else if (nm == "touch") {
            int g = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            if (failed()) return;
            props.push_back({51, intToStr(g)});
            if (asBool(valueOr("hold"), call.line, call.col, "hold")) props.push_back({81, "1"});
            if (failed()) return;
            Value tog = valueOr("toggle");
            if (tog.type == VT::Group) tog = Value::text(tog.str);
            if (tog.type == VT::Str && tog.str != "none") {
                if (tog.str == "on") props.push_back({82, "1"});
                else if (tog.str == "off") props.push_back({82, "2"});
                else {
                    fail("touch() toggle must be none, on or off", call.line, call.col);
                    return;
                }
            }
            p.spawnTargets.push_back(g);
        } else if (nm == "pickup") {
            int item = asItem(bound["item"].v, bound["item"].line, bound["item"].col);
            double count = num("count");
            if (failed()) return;
            props.push_back({80, intToStr(item)});
            props.push_back({77, intToStr(pyInt(count))});
            if (asBool(valueOr("override"), call.line, call.col, "override")) props.push_back({139, "1"});
            if (failed()) return;
        } else if (nm == "instant_count") {
            int item = asItem(bound["item"].v, bound["item"].line, bound["item"].col);
            int g = asGroup(bound["target"].v, bound["target"].line, bound["target"].col);
            double count = num("count");
            int cmp = namedOp("cmp", instantCmps(), "comparison");
            bool activate = asBool(valueOr("activate"), call.line, call.col, "activate");
            if (failed()) return;
            props.push_back({80, intToStr(item)});
            props.push_back({51, intToStr(g)});
            props.push_back({77, intToStr(pyInt(count))});
            props.push_back({88, intToStr(cmp)});
            props.push_back({56, activate ? "1" : "0"});
            if (activate) p.spawnTargets.push_back(g);
        } else if (nm == "item_edit") {
            const Bound& tb = bound.count("item") ? bound["item"] : bound["target"];
            int target = asItem(tb.v, tb.line, tb.col, "item_edit item");
            int a = asItemOrZero("a");
            int b = asItemOrZero("b");
            int op = namedOp("op", itemOps(), "item_edit operator");
            int assign = namedOp("assign", itemOps(), "item_edit assignment");
            double mod = num("mod");
            if (failed()) return;
            if (a) props.push_back({80, intToStr(a)});
            if (b) props.push_back({95, intToStr(b)});
            props.push_back({51, intToStr(target)});
            props.push_back({476, "1"});
            props.push_back({477, "1"});
            props.push_back({478, "1"});
            props.push_back({479, fmtNum(mod)});
            props.push_back({480, intToStr(assign)});
            props.push_back({481, intToStr(op)});
            props.push_back({482, "3"});
        } else if (nm == "item_compare") {
            int a = asItem(bound["a"].v, bound["a"].line, bound["a"].col, "item_compare a");
            int b = asItemOrZero("b");
            int cmp = namedOp("cmp", compareOps(), "item_compare comparison");
            int t = asGroupOrZero("true");
            int f = asGroupOrZero("false");
            if (failed()) return;
            props.push_back({80, intToStr(a)});
            if (b) props.push_back({95, intToStr(b)});
            props.push_back({476, "1"});
            props.push_back({477, "1"});
            props.push_back({479, "1"});
            props.push_back({483, "1"});
            props.push_back({480, "3"});
            props.push_back({481, "3"});
            props.push_back({482, intToStr(cmp)});
            if (t) { props.push_back({51, intToStr(t)}); p.spawnTargets.push_back(t); }
            if (f) { props.push_back({71, intToStr(f)}); p.spawnTargets.push_back(f); }
        }

        if (failed()) return;
        if (bound.count("group") && (nm == "pulse" || nm == "shake" || nm == "color_trigger" || nm == "zoom" ||
                                     nm == "camera_zoom" || nm == "camera_static" || nm == "hide_player" ||
                                     nm == "show_player" || nm == "pickup" || nm == "instant_count" ||
                                     nm == "item_edit" || nm == "item_compare" || nm == "collision" ||
                                     nm == "instant_collision")) {
            int gid = asGroup(bound["group"].v, bound["group"].line, bound["group"].col);
            if (failed()) return;
            if (std::find(groups.begin(), groups.end(), gid) == groups.end()) groups.push_back(gid);
        }
        if (bound.count("spawn") && asBool(bound["spawn"].v, bound["spawn"].line, bound["spawn"].col, "spawn")) {
            props.push_back({62, "1"});
        }
        if (failed()) return;
        if (bound.count("touch") && asBool(bound["touch"].v, bound["touch"].line, bound["touch"].col, "touch")) {
            props.push_back({11, "1"});
        }
        if (failed()) return;
        bool multi = groupDepth_ > 0 || nm == "event";
        if (bound.count("multi")) multi = asBool(bound["multi"].v, bound["multi"].line, bound["multi"].col, "multi");
        if (failed()) return;
        if (multi) props.push_back({87, "1"});
        p.id = def.id; p.x = at * GRID + 15; p.y = gy * GRID + 15; p.props = props; p.groups = groups;
        objs_.push_back(p);
    }

    void markSpawned() {
        std::set<int> spawned;
        for (auto& o : objs_) {
            if (!o.trigger) continue;
            if (o.trigGroup) spawned.insert(o.trigGroup);
            for (int g : o.spawnTargets) if (g) spawned.insert(g);
        }
        if (spawned.empty()) return;
        for (auto& o : objs_) {
            if (!o.trigger) continue;
            bool hit = false;
            for (int g : o.groups) if (spawned.count(g)) hit = true;
            if (!hit) continue;
            bool hasSpawn = false, hasMulti = false;
            for (auto& kv : o.props) {
                if (kv.first == 62) hasSpawn = true;
                if (kv.first == 87) hasMulti = true;
            }
            if (!hasSpawn) o.props.push_back({62, "1"});
            if (!hasMulti) o.props.push_back({87, "1"});
        }
    }

    std::string header() const {
        auto chan = [](int cid, const ChannelColor& c) {
            int r, g, b; rgbOf(c.hex, r, g, b);
            std::string s = "1_" + intToStr(r) + "_2_" + intToStr(g) + "_3_" + intToStr(b) + "_11_255_12_255_13_255_4_-1";
            if (c.blending) s += "_5_1";
            s += "_6_" + intToStr(cid) + "_7_" + opacityText(c.alpha) + "_15_" + opacityText(c.alpha) + "_18_0_8_1|";
            return s;
        };
        ChannelColor bgC{bg_, bgAlpha_, bgBlend_};
        ChannelColor groundC{ground_, groundAlpha_, groundBlend_};
        ChannelColor lineC{line_ ? *line_ : "#FFFFFF", lineAlpha_, lineBlend_};
        ChannelColor whiteC{"#FFFFFF", 255, false};
        std::string colors = chan(1000, bgC) + chan(1001, groundC);
        colors += chan(1002, lineC);
        colors += chan(1004, whiteC);
        for (auto& kv : channels_) colors += chan(kv.first, kv.second);
        if (!channels_.count(1)) colors += chan(1, whiteC);
        std::vector<std::string> parts = {
            "kS38", colors,
            "kA13", "0", "kA15", "0", "kA16", "0", "kA14", "",
            "kA6", "0", "kA7", "0", "kA25", "0", "kA17", "0", "kA18", "0",
            "kS39", "0", "kA2", "0", "kA3", "0", "kA8", "0",
            "kA4", intToStr(speed_),
            "kA9", "0", "kA10", twoPlayer_ ? "1" : "0", "kA22", platformer_ ? "1" : "0",
            "kA23", "0", "kA24", "0",
            "kA27", "1", "kA40", "1", "kA41", "1", "kA42", "1",
            "kA28", "0", "kA29", "0",
            "kA31", "1", "kA32", "1", "kA36", "0", "kA43", "0",
            "kA44", "0", "kA45", "1", "kA46", "0",
            "kA33", "1", "kA34", "1", "kA35", "0",
            "kA37", "1", "kA38", "1", "kA39", "1",
            "kA19", "0", "kA26", "0", "kA20", "0", "kA21", "0",
            "kA11", "0", "kA47", "0", "kA48", "1",
        };
        if (song_) { parts.push_back("kA1"); parts.push_back(intToStr(song_)); }
        std::string s;
        for (size_t i = 0; i < parts.size(); i++) { if (i) s += ","; s += parts[i]; }
        return s;
    }

    CompileResult result() const {
        CompileResult r;
        r.ok = true;
        r.levelName = levelName_;
        r.headerString = header();
        int trig = 0;
        r.objectsString.reserve(objs_.size() * 48);
        for (auto& o : objs_) {
            r.objectsString += o.toString();
            r.objectsString.push_back(';');
            if (o.trigger) trig++;
        }
        r.fullLevelString = r.headerString + ";" + r.objectsString;
        r.triggerCount = trig;
        r.objectCount = static_cast<int>(objs_.size()) - trig;
        r.groupCount = static_cast<int>(groupIds_.size());
        return r;
    }
};

}  // namespace

std::string CompileResult::formattedError() const {
    if (ok) return "";
    return "GDC+ error at line " + std::to_string(errorLine) + ", column " + std::to_string(errorCol) + ": " + errorMessage;
}

CompileResult compile(const std::string& source) {
    resetError();
    try {
        auto tokens = tokenize(stripMarkdownCodeFences(source));
        if (failed()) return errorResult();
        Program prog = Parser(std::move(tokens)).parse();
        if (failed()) return errorResult();
        return Compiler(std::move(prog)).compile();
    } catch (const std::exception& e) {
        CompileResult r;
        r.ok = false;
        r.errorMessage = std::string("internal compiler error: ") + e.what();
        r.errorLine = 1;
        r.errorCol = 1;
        return r;
    } catch (...) {
        CompileResult r;
        r.ok = false;
        r.errorMessage = "internal compiler error";
        r.errorLine = 1;
        r.errorCol = 1;
        return r;
    }
}

}  // namespace gdc
